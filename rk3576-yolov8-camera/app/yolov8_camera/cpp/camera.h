#pragma once

#include "common.h"

#include <chrono>
#include <cstddef>
#include <vector>

// 这里单独计量 poll 等待和像素转换，便于区分相机供帧与 CPU 处理。
struct CameraFrameTiming {
    std::chrono::steady_clock::duration wait{};
    std::chrono::steady_clock::duration conversion{};
};

class Camera {
public:
    Camera() = default;
    ~Camera();
    Camera(const Camera&) = delete;
    Camera& operator=(const Camera&) = delete;

    bool open(const char* device);
    // The RGB buffer stays valid until the next read or until the Camera is destroyed.
    bool read(image_buffer_t& image, CameraFrameTiming* timing = nullptr);

private:
    struct Buffer {
        void* address;
        std::size_t size;
    };

    void convert_rgb(const unsigned char* nv12);

    int fd_ = -1;
    unsigned int type_ = 0;
    bool multiplanar_ = false;
    bool streaming_ = false;
    int width_ = 0;
    int height_ = 0;
    std::size_t stride_ = 0;
    bool full_range_ = false;
    bool bt709_ = false;
    std::vector<Buffer> buffers_;
    std::vector<unsigned char> rgb_;
};
