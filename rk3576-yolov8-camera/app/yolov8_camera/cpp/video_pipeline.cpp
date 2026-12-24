#include "video_pipeline.h"

#include "camera.h"
#include "detection.h"
#include "live_output.h"
#include "preview/preview.h"
#ifdef ENABLE_RECORDING
#include "event_recorder.h"
#endif

#include <chrono>
#include <cstdio>
#include <thread>

namespace {

constexpr unsigned int kStableFrames = 100;
constexpr unsigned int kRetriesBeforePause = 3;

} // namespace

VideoPipeline::VideoPipeline(Detector &detector, Preview &preview, EventRecorder *recorder,
                             const std::atomic<bool> &stopping, LiveOutput *live)
    : detector_(detector), preview_(preview), recorder_(recorder), stopping_(stopping), live_(live)
{
}

// 事件模式即使还没开始写文件，也需要持续检测是否有人入镜。
bool VideoPipeline::needs_capture() const
{
    return !stopping_.load() &&
           (recorder_ != nullptr || preview_.active.load() || (live_ && live_->needs_frames()));
}

void VideoPipeline::run(const char *device)
{
    while (!stopping_.load()) {
        if (!needs_capture()) {
            restarts_ = 0;
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            continue;
        }

        capture_stream(device);
#ifdef ENABLE_RECORDING
        if (recorder_) {
            recorder_->finish();
        }
#endif
        // 所有输出都不再需要画面或服务停止时，无需重开设备。
        if (needs_capture()) {
            wait_before_retry();
        }
    }
}

// 一次开流对应一个 Camera，返回时先释放设备，再由 run 决定是否重试。
void VideoPipeline::capture_stream(const char *device)
{
    Camera camera;
    if (!camera.open(device)) {
        return;
    }

    unsigned int healthy_frames = 0;
    image_buffer_t image{};
    CameraFrameTiming camera_timing{};
    DetectionFrameTiming detection_timing{};
    while (needs_capture() && camera.read(image, &camera_timing)) {
        // 调用成功与检测到人物是两个独立结果。
        bool person = false;
        if (!detector_.detect_and_draw(image, false, &detection_timing,
                                       recorder_ ? &person : nullptr)) {
            return;
        }

        // 各路输出共用本帧的检测结果。下次 read 会复用相机的 RGB 内存。
#ifdef ENABLE_RECORDING
        if (recorder_) {
            recorder_->process_frame(image, person);
        }
#endif
        if (preview_.active.load()) {
            preview_.publish(image, camera_timing, detection_timing);
        }

        if (live_ && live_->needs_frames()) {
            // 查询后播放器仍可能断开。只丢弃这次直播输出，不能中断录像或重开相机。
            (void)live_->publish(image);
        }

        // 连续处理一段正常帧后清零，避免把零星故障累计成连续失败。
        if (++healthy_frames == kStableFrames) {
            restarts_ = 0;
            healthy_frames = 0;
        }
    }
}

// 保留原来的退避策略，连续失败时避免频繁重开相机。
void VideoPipeline::wait_before_retry()
{
    if (++restarts_ >= kRetriesBeforePause) {
        std::fprintf(stderr, "[camera] capture stalled, retrying after a pause\n");
        std::this_thread::sleep_for(std::chrono::seconds(2));
        restarts_ = 0;
    } else {
        std::fprintf(stderr, "[camera] capture interrupted, reopening (%u/%u)\n", restarts_,
                     kRetriesBeforePause);
        std::this_thread::sleep_for(std::chrono::milliseconds(250));
    }
}
