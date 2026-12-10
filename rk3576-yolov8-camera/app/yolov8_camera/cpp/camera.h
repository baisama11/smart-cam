#pragma once

#include "common.h"
#include "im2d_version.h"
#include "im2d_type.h"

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
    Camera(const Camera &) = delete;
    Camera &operator=(const Camera &) = delete;

    bool open(const char *device);
    // 输出的 RGB 缓冲区在下一次取帧或 Camera 销毁前有效。
    bool read(image_buffer_t &image, CameraFrameTiming *timing = nullptr);
    /** @brief 查询上一次取帧是否在等待相机供帧时超时。 */
    bool timed_out() const
    {
        return timed_out_;
    }

private:
    struct Buffer {
        void *address;
        std::size_t size;
        int dma_fd;
        rga_buffer_handle_t rga_handle;
    };

    void close();
    void init_rga_conversion();
    void release_rga_conversion();
    bool convert_rgb_rga(const Buffer &buffer);
    void convert_rgb(const Buffer &buffer, std::size_t offset);
    void convert_rgb_cpu(const unsigned char *nv12);

    int fd_ = -1;
    unsigned int type_ = 0;
    bool multiplanar_ = false;
    bool streaming_ = false;
    bool timed_out_ = false;
    int width_ = 0;
    int height_ = 0;
    std::size_t stride_ = 0;
    bool full_range_ = false;
    bool bt709_ = false;
    rga_buffer_handle_t rga_rgb_handle_ = 0;
    bool rga_reported_ = false;
    std::vector<Buffer> buffers_;
    std::vector<unsigned char> rgb_;
};
