#include "rtsp_server.h"

#include <cstdio>
#include <gst/video/video-event.h>

namespace {

// 中途加入共享码流的播放器缺少此前的参考帧。每次 PLAY 时请求尽快发送带参数集的关键帧。
void request_keyframe(GstRTSPClient *, GstRTSPContext *context, gpointer)
{
    auto *media = context->media;
    if (!media && context->sessmedia) {
        media = gst_rtsp_session_media_get_media(context->sessmedia);
    }
    if (!media) {
        return;
    }

    auto *pipeline = gst_rtsp_media_get_element(media);
    if (!pipeline) {
        return;
    }
    auto *encoder = gst_bin_get_by_name_recurse_up(GST_BIN(pipeline), "encoder");
    if (encoder) {
        gst_element_send_event(
            encoder, gst_video_event_new_upstream_force_key_unit(GST_CLOCK_TIME_NONE, TRUE, 0));
        gst_object_unref(encoder);
    }
    gst_object_unref(pipeline);
}

void client_connected(GstRTSPServer *, GstRTSPClient *client, gpointer)
{
    g_signal_connect(client, "play-request", G_CALLBACK(request_keyframe), nullptr);
}

} // namespace

bool RtspServer::listen(GstRTSPMediaFactory *factory)
{
    server_ = gst_rtsp_server_new();
    gst_rtsp_server_set_service(server_, "8554");
    g_signal_connect(server_, "client-connected", G_CALLBACK(client_connected), nullptr);
    gst_rtsp_media_factory_set_shared(factory, TRUE);
    gst_rtsp_media_factory_set_protocols(factory, GST_RTSP_LOWER_TRANS_TCP);

    auto *mounts = gst_rtsp_server_get_mount_points(server_);
    gst_rtsp_mount_points_add_factory(mounts, "/camera", factory);
    g_object_unref(mounts);

    listener_ = gst_rtsp_server_attach(server_, nullptr);
    if (!listener_) {
        std::fprintf(stderr, "Cannot listen on TCP port 8554\n");
        return false;
    }
    std::printf("Open rtsp://<board-ip>:8554/camera in VLC. Press Ctrl+C to stop.\n");
    std::fflush(stdout);
    return true;
}

RtspServer::~RtspServer()
{
    if (!server_) {
        return;
    }
    // 主循环已退出。先移除监听，再关闭已有连接。
    if (listener_) {
        g_source_remove(listener_);
    }
    GList *clients = gst_rtsp_server_client_filter(
        server_, [](GstRTSPServer *, GstRTSPClient *, gpointer) { return GST_RTSP_FILTER_REF; },
        nullptr);
    for (GList *entry = clients; entry; entry = entry->next) {
        gst_rtsp_client_close(GST_RTSP_CLIENT(entry->data));
    }
    g_list_free_full(clients, g_object_unref);
    g_object_unref(server_);
}
