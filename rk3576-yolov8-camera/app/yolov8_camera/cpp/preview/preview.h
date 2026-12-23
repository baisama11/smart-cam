#pragma once

#include "preview_channel.h"
#include "camera.h"
#include "detection.h"
#include "turbojpeg.h"

#include <atomic>
#include <chrono>
#include <memory>

// 一帧 JPEG 与产生它的分段耗时一起交给发送线程，跳帧时统计仍与画面对应。
struct PreviewFrame {
    std::unique_ptr<unsigned char, decltype(&tjFree)> jpeg{nullptr, tjFree};
    unsigned long jpeg_size = 0;
    CameraFrameTiming camera;
    DetectionFrameTiming detector;
    std::chrono::steady_clock::duration encoding{};
};

/** @brief 将画好框的 RGB 图像压缩成 JPEG，交给浏览器发送线程。 */
class Preview {
public:
    /** @brief 服务启动时初始化一次压缩器，失败时返回 false。 */
    bool open();

    /**
     * @brief 在采集线程中同步压缩并发布一帧，失败时保留上一帧。
     * @param[in] image 本次调用期间有效的 RGB 图像。
     * @param[in] camera_timing 当前帧的等待和转色耗时。
     * @param[in] detection_timing 当前帧的检测和画框耗时。
     */
    void publish(const image_buffer_t &image, const CameraFrameTiming &camera_timing,
                 const DetectionFrameTiming &detection_timing);

    // 服务维护观看状态，发送线程从通道取走最新帧。
    std::atomic<bool> active{false};
    PreviewChannel channel;

private:
    std::unique_ptr<void, decltype(&tjDestroy)> encoder_{nullptr, tjDestroy};
};
