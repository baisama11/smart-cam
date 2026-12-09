#pragma once

#include "yolov8.h"

#include <mutex>

class Detector {
public:
    ~Detector();
    bool open(const char* model_path);
    bool detect_and_draw(image_buffer_t& image, bool report_objects);

private:
    rknn_app_context_t context_{};
    std::mutex inference_mutex_;
};
