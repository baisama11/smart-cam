#pragma once

#include "yolov8.h"

#include <chrono>
#include <cstdint>
#include <mutex>
#include <vector>

/** @brief 分开计量检测和画框。检测耗时包含等锁、预处理、推理和后处理。 */
struct DetectionFrameTiming {
    std::chrono::steady_clock::duration detection{};
    std::chrono::steady_clock::duration drawing{};
};

/** @brief 在启动时加载 YOLOv8 模型，逐帧复用 RKNN 上下文和模型输入缓冲区。 */
class Detector {
public:
    ~Detector();

    /**
     * @brief 启动时加载 COCO 标签和模型，按输入尺寸分配一帧 RGB 空间。
     * @param[in] model_path RKNN 模型文件路径。
     * @return 标签、模型和输入缓冲区均就绪时返回 true。
     */
    bool open(const char *model_path);

    /**
     * @brief 检测目标，在输入图像上直接绘制检测框和类别标签。
     * @param[in,out] image 可写的 RGB 图像，调用期间由当前线程独占像素。
     * @param[in] report_objects 是否向终端打印每个目标及目标总数。
     * @param[out] timing 可选的分段耗时，传 nullptr 时不计时。
     * @param[out] person_detected 可选的人物标志，供录像器判断是否触发录像。
     * @return 推理接口报错时返回 false。成功时即使没有目标也返回 true。
     * @note 仅在返回 true 时读取输出参数。是否有人由 person_detected 单独报告。
     */
    bool detect_and_draw(image_buffer_t &image, bool report_objects,
                         DetectionFrameTiming *timing = nullptr, bool *person_detected = nullptr);

private:
    rknn_app_context_t context_{};
    // 同一把锁保护模型上下文和输入像素，画框只使用本次调用的检测结果。
    std::mutex inference_mutex_;
    std::vector<std::uint8_t> input_buffer_;
};
