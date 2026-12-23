#pragma once

#include <atomic>

class Detector;
class EventRecorder;
class Preview;

/**
 * @brief 为网页预览和事件录像共用一路采集和检测。
 *
 * 服务持有检测器、预览、可选录像器和退出标志，直到采集线程退出。
 * Camera 仅在有需求时打开。录像器自行决定何时写入文件。
 */
class VideoPipeline {
public:
    /**
     * @param[in,out] detector 已加载模型的检测器。
     * @param[in,out] preview 服务更新观看状态，采集线程向它交付画好框的图像。
     * @param[in,out] recorder 事件模式下的录像器，普通预览传 nullptr。
     * @param[in] stopping 服务收到退出信号时置位。
     */
    VideoPipeline(Detector &detector, Preview &preview, EventRecorder *recorder,
                  const std::atomic<bool> &stopping);

    /**
     * @brief 在服务创建的采集线程中运行，直到服务停止。
     * @param[in] device V4L2 设备路径，运行期间须保持有效。
     */
    void run(const char *device);

private:
    bool needs_capture() const;
    void capture_stream(const char *device);
    void wait_before_retry();

    Detector &detector_;
    Preview &preview_;
    EventRecorder *recorder_;
    const std::atomic<bool> &stopping_;
    unsigned int restarts_ = 0;
};
