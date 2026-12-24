/**
 * @file
 * @brief 在相机应用与 RKNN 模型之间传递图像和检测结果。
 * 检测框已还原到原图坐标，直接画到当前 RGB 帧上，供预览与录像共用。
 */
#include "detection.h"

#include "image_drawing.h"

#include <cstdio>
#include <new>

// 释放 RKNN 模型上下文和后处理用的类别表。
Detector::~Detector()
{
    release_yolov8_model(&context_);
    deinit_post_process();
}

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
    // 只在启动时分配。推理期间不再改变 vector 的大小，析构时自动释放。
    try {
        input_buffer_.resize(context_.model_input_bytes);
    } catch (const std::bad_alloc &) {
        std::fprintf(stderr, "Cannot allocate %d bytes for YOLOv8 input\n",
                     context_.model_input_bytes);
        release_yolov8_model(&context_);
        return false;
    }
    return true;
}

bool Detector::detect_and_draw(image_buffer_t &image, bool report_objects,
                               DetectionFrameTiming *timing, bool *person_detected)
{
    using Clock = std::chrono::steady_clock;

    object_detect_result_list detections{};
    const auto detection_started = timing ? Clock::now() : Clock::time_point{};
    {
        // 从 letterbox 写入到同步推理返回都持锁，避免另一帧覆盖正在使用的像素。
        std::lock_guard<std::mutex> lock(inference_mutex_);
        if (inference_yolov8_model(&context_, &image, input_buffer_.data(), input_buffer_.size(),
                                   &detections) != 0) {
            std::fprintf(stderr, "YOLOv8 inference failed\n");
            return false;
        }
    }

    // 类别编号取决于模型。当前 COCO 模型中 0 对应 person。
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
