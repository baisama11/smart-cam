#pragma once

#include "yolov8.h"

#include <chrono>
#include <mutex>

/** @brief 分开计量检测和画框。检测耗时包含等锁、预处理、推理和后处理。 */
struct DetectionFrameTiming {
    std::chrono::steady_clock::duration detection{};
    std::chrono::steady_clock::duration drawing{};
};

/** @brief 在启动时加载一次 YOLOv8 模型，逐帧复用 RKNN 上下文进行检测。 */
class Detector {
public:
    ~Detector();

    /**
     * @brief 从当前工作目录加载 COCO 标签，初始化模型。
     * @param[in] model_path RKNN 模型文件路径。
     * @return 后处理和模型初始化均报告成功时返回 true。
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
    std::mutex inference_mutex_;
};
