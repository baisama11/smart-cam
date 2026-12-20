/**
 * @file
 * @brief 由 GStreamer 采集并发送 RTSP 视频，在编码前通过 overlay_probe 调用检测器。
 * 该路径不经过网页服务的 capture_frames，也不使用 Camera 的 RGB 缓冲区。
 */
#include "rtsp_stream.h"

#include "detection.h"

#include <glib-unix.h>
#include <gst/rtsp-server/rtsp-server.h>
#include <gst/video/video.h>

#include <csignal>
#include <cstdio>
#include <cstring>
#include <limits>
#include <new>
#include <string>
#include <vector>

namespace {

// queue 只保留一帧等待处理，满时丢弃旧帧以减少预览延迟。
// overlay 是检测回调的挂载点。回调在 RGB 上画框，再转 I420、编码 H.264、打包为 RTP。
constexpr char kPipeline[] =
    "( v4l2src name=camera ! video/x-raw,width=1280,height=720 ! "
    "queue max-size-buffers=1 max-size-bytes=0 max-size-time=0 leaky=downstream ! "
    "videoconvert ! video/x-raw,format=RGB ! identity name=overlay ! "
    "videoconvert ! video/x-raw,format=I420 ! "
    "x264enc tune=zerolatency speed-preset=ultrafast bitrate=2000 key-int-max=30 ! "
    "rtph264pay name=pay0 pt=96 config-interval=-1 )";

// 媒体工厂创建管线时读取此配置，回调解绑时由销毁函数释放。
struct StreamConfig {
    std::string device;
    std::shared_ptr<Detector> detector;
};

// 每条管线的检测回调各自持有临时像素缓冲区和失败标志。
struct OverlayState {
    std::shared_ptr<Detector> detector;
    std::vector<unsigned char> packed_rgb;
    bool failed;
};

// 把 GStreamer 的 RGB 帧交给检测器画框，并处理行尾填充。
bool draw_frame(GstVideoFrame &frame, OverlayState &state)
{
    const int width = GST_VIDEO_FRAME_WIDTH(&frame);
    const int height = GST_VIDEO_FRAME_HEIGHT(&frame);
    const int stride = GST_VIDEO_FRAME_PLANE_STRIDE(&frame, 0);
    if (width <= 0 || height <= 0 || stride <= 0) {
        return false;
    }
    const std::size_t row_bytes = static_cast<std::size_t>(width) * 3;
    const std::size_t image_bytes = row_bytes * height;
    if (row_bytes > static_cast<std::size_t>(stride) ||
        image_bytes > std::numeric_limits<int>::max()) {
        return false;
    }

    auto *pixels = static_cast<unsigned char *>(GST_VIDEO_FRAME_PLANE_DATA(&frame, 0));
    image_buffer_t image{
        width, height, width, height, IMAGE_FORMAT_RGB888, pixels, static_cast<int>(image_bytes),
        -1};
    if (row_bytes == static_cast<std::size_t>(stride)) {
        return state.detector->detect_and_draw(image, false);
    }

    // 绘图函数要求行间无填充。先逐行复制有效像素，画框后再按原行距写回。
    try {
        state.packed_rgb.resize(image_bytes);
    } catch (const std::bad_alloc &) {
        return false;
    }
    image.virt_addr = state.packed_rgb.data();
    for (std::size_t row = 0; row < static_cast<std::size_t>(height); ++row) {
        std::memcpy(image.virt_addr + row * row_bytes, pixels + row * stride, row_bytes);
    }
    if (!state.detector->detect_and_draw(image, false)) {
        return false;
    }
    for (std::size_t row = 0; row < static_cast<std::size_t>(height); ++row) {
        std::memcpy(pixels + row * stride, image.virt_addr + row * row_bytes, row_bytes);
    }
    return true;
}

// 取得视频格式并把缓冲区映射为可写帧，画完框后解除映射。
bool paint_buffer(GstPad *pad, GstPadProbeInfo *probe, OverlayState &state)
{
    GstCaps *caps = gst_pad_get_current_caps(pad);
    if (!caps) {
        return false;
    }
    GstVideoInfo info{};
    const bool rgb = gst_video_info_from_caps(&info, caps) &&
                     GST_VIDEO_INFO_FORMAT(&info) == GST_VIDEO_FORMAT_RGB;
    gst_caps_unref(caps);
    if (!rgb) {
        return false;
    }

    // 共享缓冲区可能产生可写副本。把实际使用的缓冲区交还给管线，编码器才能看到画框。
    GstBuffer *buffer = gst_buffer_make_writable(GST_PAD_PROBE_INFO_BUFFER(probe));
    GST_PAD_PROBE_INFO_DATA(probe) = buffer;
    GstVideoFrame frame{};
    if (!buffer || !gst_video_frame_map(&frame, &info, buffer, GST_MAP_READWRITE)) {
        return false;
    }
    const bool drawn = draw_frame(frame, state);
    gst_video_frame_unmap(&frame);
    return drawn;
}

// 在编码前拦截每帧做检测。处理失败时丢弃该帧并向管道报告错误。
GstPadProbeReturn overlay_probe(GstPad *pad, GstPadProbeInfo *probe, gpointer user_data)
{
    auto &state = *static_cast<OverlayState *>(user_data);
    if (state.failed) {
        return GST_PAD_PROBE_DROP;
    }
    if (paint_buffer(pad, probe, state)) {
        return GST_PAD_PROBE_OK;
    }
    state.failed = true;
    GstElement *overlay = gst_pad_get_parent_element(pad);
    GST_ELEMENT_ERROR(overlay, STREAM, FAILED, ("YOLOv8 could not process an RGB frame"),
                      (nullptr));
    gst_object_unref(overlay);
    return GST_PAD_PROBE_DROP;
}

// 给新建的 RTSP 管道设置相机设备，并挂上逐帧检测回调。
void configure_media(GstRTSPMediaFactory *, GstRTSPMedia *media, gpointer user_data)
{
    const auto &config = *static_cast<const StreamConfig *>(user_data);
    GstElement *pipeline = gst_rtsp_media_get_element(media);
    GstElement *camera = gst_bin_get_by_name_recurse_up(GST_BIN(pipeline), "camera");
    g_object_set(camera, "device", config.device.c_str(), nullptr);

    GstElement *overlay = gst_bin_get_by_name_recurse_up(GST_BIN(pipeline), "overlay");
    GstPad *pad = gst_element_get_static_pad(overlay, "src");
    // configure_media() 返回后，每帧仍会调用探针。移除探针时由销毁回调释放 state。
    auto *state = new OverlayState{config.detector, {}, false};
    gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER, overlay_probe, state,
                      [](gpointer data) { delete static_cast<OverlayState *>(data); });

    gst_object_unref(pad);
    gst_object_unref(overlay);
    gst_object_unref(camera);
    gst_object_unref(pipeline);
}

// 收到停止信号时退出 GStreamer 主循环，交给调用方释放服务资源。
gboolean quit_loop(gpointer data)
{
    g_main_loop_quit(static_cast<GMainLoop *>(data));
    return G_SOURCE_CONTINUE;
}

} // namespace

bool run_rtsp_stream(const char *device, const std::shared_ptr<Detector> &detector)
{
    GError *error = nullptr;
    if (!gst_init_check(nullptr, nullptr, &error)) {
        std::fprintf(stderr, "Cannot initialize GStreamer: %s\n",
                     error ? error->message : "unknown error");
        g_clear_error(&error);
        return false;
    }

    // 启动时先验证管线能否构建。客户端请求媒体时才创建实际使用的管线。
    GstElement *check = gst_parse_launch(kPipeline, &error);
    if (check) {
        gst_object_unref(check);
    }
    if (error || !check) {
        std::fprintf(stderr, "Cannot create RTSP pipeline: %s\n",
                     error ? error->message : "unknown error");
        g_clear_error(&error);
        return false;
    }

    GstRTSPServer *server = gst_rtsp_server_new();
    gst_rtsp_server_set_service(server, "8554");
    GstRTSPMediaFactory *factory = gst_rtsp_media_factory_new();
    gst_rtsp_media_factory_set_launch(factory, kPipeline);
    // 共享同一路媒体，避免每个客户端都尝试单独打开摄像头。
    gst_rtsp_media_factory_set_shared(factory, TRUE);
    gst_rtsp_media_factory_set_protocols(factory, GST_RTSP_LOWER_TRANS_TCP);
    g_signal_connect_data(
        factory, "media-configure", G_CALLBACK(configure_media), new StreamConfig{device, detector},
        [](gpointer data, GClosure *) { delete static_cast<StreamConfig *>(data); },
        static_cast<GConnectFlags>(0));

    GstRTSPMountPoints *mounts = gst_rtsp_server_get_mount_points(server);
    gst_rtsp_mount_points_add_factory(mounts, "/camera", factory);
    g_object_unref(mounts);

    const guint server_source = gst_rtsp_server_attach(server, nullptr);
    if (server_source == 0) {
        std::fprintf(stderr, "Cannot listen on TCP port 8554\n");
        g_object_unref(server);
        return false;
    }

    GMainLoop *loop = g_main_loop_new(nullptr, FALSE);
    const guint sigint_source = g_unix_signal_add(SIGINT, quit_loop, loop);
    const guint sigterm_source = g_unix_signal_add(SIGTERM, quit_loop, loop);
    std::printf("Open rtsp://<board-ip>:8554/camera in VLC. Press Ctrl+C to stop.\n");
    std::fflush(stdout);
    g_main_loop_run(loop);

    // 先停止接收新连接，再关闭现有客户端并释放遍历时取得的引用。
    g_source_remove(server_source);
    g_source_remove(sigint_source);
    g_source_remove(sigterm_source);
    GList *clients = gst_rtsp_server_client_filter(
        server, [](GstRTSPServer *, GstRTSPClient *, gpointer) { return GST_RTSP_FILTER_REF; },
        nullptr);
    for (GList *entry = clients; entry; entry = entry->next) {
        gst_rtsp_client_close(GST_RTSP_CLIENT(entry->data));
    }
    g_list_free_full(clients, g_object_unref);
    g_main_loop_unref(loop);
    g_object_unref(server);
    return true;
}
