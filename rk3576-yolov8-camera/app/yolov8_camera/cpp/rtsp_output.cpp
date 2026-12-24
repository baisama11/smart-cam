/**
 * @file
 * @brief 共享模式从 VideoPipeline 接收画好框的 RGB 帧，不再打开摄像头或运行检测。
 */
#include "live_output.h"

#include "gst_pipeline_check.h"
#include "gst_rgb_frame.h"
#include "rtsp_server.h"

#include <gst/app/gstappsrc.h>

#include <atomic>
#include <cstdio>
#include <mutex>
#include <system_error>
#include <thread>

namespace {

// 直播独立编码。队列满时丢弃等待中的旧帧，采集线程不等待播放器消费。
// x264enc 已提供 SPS/PPS。禁止打包器在同一 IDR 帧的切片之间重复插入，避免解码器误判帧边界。
constexpr char kPipeline[] =
    "( appsrc name=frames is-live=true format=time do-timestamp=true block=false "
    "max-bytes=0 max-buffers=1 leaky-type=downstream "
    "! videoconvert ! video/x-raw,format=I420 "
    "! x264enc name=encoder tune=zerolatency speed-preset=ultrafast bitrate=2000 key-int-max=30 "
    "! rtph264pay name=pay0 pt=96 config-interval=0 )";

// 一次媒体会话对应一个输入端。只有采集线程调用 push，重连后用首帧重新协商尺寸。
struct Session {
    explicit Session(GstAppSrc *input) : source(input)
    {
    }
    ~Session()
    {
        gst_object_unref(source);
    }

    bool push(const image_buffer_t &image)
    {
        if (image.width != info.width || image.height != info.height) {
            GstVideoInfo next{};
            if (image.width <= 0 || image.height <= 0 ||
                !gst_video_info_set_format(&next, GST_VIDEO_FORMAT_RGB, image.width,
                                           image.height)) {
                return false;
            }
            next.fps_n = 15;
            next.fps_d = 1;
            GstCaps *caps = gst_video_info_to_caps(&next);
            if (!caps) {
                return false;
            }
            gst_app_src_set_caps(source, caps);
            gst_caps_unref(caps);
            info = next;
        }

        GstBuffer *buffer = copy_rgb_frame(image, info);
        if (!buffer) {
            return false;
        }
        GST_BUFFER_DURATION(buffer) = GST_SECOND / info.fps_n;
        // appsrc 按当前媒体时钟打时间戳，并接管 buffer，包括断开导致的推送失败。
        return gst_app_src_push_buffer(source, buffer) == GST_FLOW_OK;
    }

    GstAppSrc *source;
    GstVideoInfo info{};
};

// 工厂和媒体回调可能晚于服务对象退出。回调只持有这个交接状态，不访问采集线程。
struct Input {
    std::mutex mutex;
    GstRTSPMedia *owner = nullptr; // 只用来比较媒体身份。
    std::shared_ptr<Session> target;
};

using InputRef = std::shared_ptr<Input>;

void release_input(gpointer data, GClosure *)
{
    delete static_cast<InputRef *>(data);
}

void detach(GstRTSPMedia *media, gpointer data)
{
    auto &input = **static_cast<InputRef *>(data);
    std::shared_ptr<Session> previous;
    {
        std::lock_guard<std::mutex> lock(input.mutex);
        if (media != input.owner) {
            return; // 旧媒体的迟到通知不能撤销新会话。
        }
        input.owner = nullptr;
        previous.swap(input.target);
    }
}

// 在播放器等待第一帧时就发布需求。共享媒体解除准备后才撤销，单个观众离开不影响其他人。
void configure(GstRTSPMediaFactory *, GstRTSPMedia *media, gpointer data)
{
    auto &input = *static_cast<InputRef *>(data);
    auto *pipeline = gst_rtsp_media_get_element(media);
    auto *source = gst_bin_get_by_name_recurse_up(GST_BIN(pipeline), "frames");
    gst_object_unref(pipeline);
    if (!source) {
        return;
    }

    auto session = std::make_shared<Session>(GST_APP_SRC(source));
    g_signal_connect_data(media, "unprepared", G_CALLBACK(detach), new InputRef(input),
                          release_input, static_cast<GConnectFlags>(0));
    std::lock_guard<std::mutex> lock(input->mutex);
    input->owner = media;
    input->target.swap(session);
}

class RtspOutput final : public LiveOutput {
public:
    bool start()
    {
        if (!check_gst_pipeline(kPipeline, "shared rtsp")) {
            return false;
        }
        auto *factory = gst_rtsp_media_factory_new();
        gst_rtsp_media_factory_set_launch(factory, kPipeline);
        g_signal_connect_data(factory, "media-configure", G_CALLBACK(configure),
                              new InputRef(input_), release_input, static_cast<GConnectFlags>(0));
        if (!server_.listen(factory)) {
            return false;
        }

        // HTTP 主线程负责退出信号。直播线程只处理 GLib 事件，不接管进程的信号处理器。
        try {
            worker_ = std::thread([this] {
                while (!stopping_.load()) {
                    g_main_context_iteration(nullptr, TRUE);
                }
            });
        } catch (const std::system_error &e) {
            std::fprintf(stderr, "Cannot start RTSP thread: %s\n", e.what());
            return false;
        }
        return true;
    }

    ~RtspOutput() override
    {
        if (worker_.joinable()) {
            stopping_.store(true);
            g_main_context_wakeup(g_main_context_default());
            worker_.join();
        }
    }

    bool needs_frames() const override
    {
        std::lock_guard<std::mutex> lock(input_->mutex);
        return input_->target != nullptr;
    }

    bool publish(const image_buffer_t &image) override
    {
        std::shared_ptr<Session> session;
        {
            std::lock_guard<std::mutex> lock(input_->mutex);
            session = input_->target;
        }
        // 取帧期间可能已断开。持有当前会话直到送帧完成，像素复制与推送都在锁外。
        return session && session->push(image);
    }

private:
    InputRef input_ = std::make_shared<Input>();
    RtspServer server_;
    std::atomic<bool> stopping_{false};
    std::thread worker_;
};

} // namespace

std::unique_ptr<LiveOutput> start_rtsp_output()
{
    std::unique_ptr<RtspOutput> output(new RtspOutput);
    if (!output->start()) {
        return nullptr;
    }
    return output;
}
