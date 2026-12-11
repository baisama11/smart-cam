#include "detection.h"

#include "image_drawing.h"

#include <cstdio>

// 释放 RKNN 模型上下文和后处理用的类别表。
Detector::~Detector()
{
    release_yolov8_model(&context_);
    deinit_post_process();
}

// 从当前工作目录加载类别表，并初始化指定的 RKNN 模型。
bool Detector::open(const char *model_path)
{
    if (init_post_process() != 0) {
        std::fprintf(stderr, "Run from the directory containing model/coco_80_labels_list.txt\n");
        return false;
    }
    if (init_yolov8_model(model_path, &context_) != 0) {
        std::fprintf(stderr, "Cannot initialize YOLOv8 model: %s\n", model_path);
        return false;
    }
    return true;
}

/**
 * @brief 调用 Model Zoo 完成检测，再用原图坐标绘制检测框和文字。
 *
 * @param[in,out] image 要检测和绘制的 RGB 图像。
 * @param[in] report_objects 是否在终端打印检测结果。
 * @param[out] timing 可选的检测和绘制耗时。检测时间包含预处理、推理和后处理。
 * @param[out] person_detected 可选的输出，当前帧存在 COCO person 类时置为 true。
 * @return 检测和绘制完成返回 true，检测失败返回 false。
 */
bool Detector::detect_and_draw(image_buffer_t &image, bool report_objects,
                               DetectionFrameTiming *timing, bool *person_detected)
{
    using Clock = std::chrono::steady_clock;

    object_detect_result_list detections{};
    const auto detection_started = timing ? Clock::now() : Clock::time_point{};
    {
        // RTSP media may be created concurrently. A context runs one inference at a time.
        std::lock_guard<std::mutex> lock(inference_mutex_);
        if (inference_yolov8_model(&context_, &image, &detections) != 0) {
            std::fprintf(stderr, "YOLOv8 inference failed\n");
            return false;
        }
    }

    constexpr int kCocoPerson = 0;
    if (person_detected) {
        *person_detected = false;
    }
    const auto drawing_started = timing ? Clock::now() : Clock::time_point{};
    for (int i = 0; i < detections.count; ++i) {
        const auto &detection = detections.results[i];
        if (person_detected && detection.cls_id == kCocoPerson) {
            *person_detected = true;
        }
        const auto &box = detection.box;
        const char *name = coco_cls_to_name(detection.cls_id);
        if (report_objects) {
            std::printf("%s @ (%d %d %d %d) %.3f\n", name, box.left, box.top, box.right, box.bottom,
                        detection.prop);
        }
        draw_rectangle(&image, box.left, box.top, box.right - box.left, box.bottom - box.top,
                       COLOR_BLUE, 3);
        char label[100];
        std::snprintf(label, sizeof(label), "%s %.1f%%", name, detection.prop * 100);
        draw_text(&image, label, box.left, box.top > 16 ? box.top - 16 : 0, COLOR_RED, 12);
    }
    if (timing) {
        timing->detection = drawing_started - detection_started;
        timing->drawing = Clock::now() - drawing_started;
    }
    if (report_objects) {
        std::printf("%d detections\n", detections.count);
    }
    return true;
}
