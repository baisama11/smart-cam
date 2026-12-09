#pragma once

#include "common.h"

#include <cstddef>
#include <vector>

class Camera {
public:
    Camera() = default;
    ~Camera();
    Camera(const Camera&) = delete;
    Camera& operator=(const Camera&) = delete;

    bool open(const char* device);
    // The RGB buffer stays valid until the next read or until the Camera is destroyed.
    bool read(image_buffer_t& image);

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
