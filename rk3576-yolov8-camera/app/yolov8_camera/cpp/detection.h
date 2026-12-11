#pragma once

#include "yolov8.h"

#include <chrono>
#include <mutex>

struct DetectionFrameTiming {
    std::chrono::steady_clock::duration detection{};
    std::chrono::steady_clock::duration drawing{};
};

class Detector {
public:
    ~Detector();
    bool open(const char *model_path);
    bool detect_and_draw(image_buffer_t &image, bool report_objects,
                         DetectionFrameTiming *timing = nullptr, bool *person_detected = nullptr);

private:
    rknn_app_context_t context_{};
    std::mutex inference_mutex_;
};
