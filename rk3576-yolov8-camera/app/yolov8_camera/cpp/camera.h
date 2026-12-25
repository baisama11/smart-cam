#pragma once

#include "common.h"
#include "rgb_buffer.h"
#include "im2d_version.h"
#include "im2d_type.h"

#include <chrono>
#include <cstddef>
#include <vector>

/** @brief 分别记录 poll 等待相机供帧的时间和 RGA 或 CPU 转色的时间。 */
struct CameraFrameTiming {
    std::chrono::steady_clock::duration wait{};
    std::chrono::steady_clock::duration conversion{};
};

/**
 * @brief 管理一路 V4L2 采集流，将驱动提供的 NV12 帧转换为 RGB888。
 *
 * 同一采集线程先调用 open()，再循环调用 read()。对象独占设备和缓冲区，
 * 析构时停止采集并释放资源。禁止拷贝以避免重复关闭同一设备。
 */
class Camera {
public:
    Camera() = default;
    ~Camera();
    Camera(const Camera &) = delete;
    Camera &operator=(const Camera &) = delete;

    /**
     * @brief 关闭旧采集流，协商图像格式，准备缓冲区并启动采集。
     * @param[in] device V4L2 设备路径，例如 /dev/video11。
     * @return 开流成功返回 true。RGA 初始化失败时仍可使用 CPU 转色。
     */
    bool open(const char *device);

    /**
     * @brief 等待一帧图像，转色后把 NV12 缓冲区归还驱动。
     * @param[out] image 成功时指向 Camera 内部的 RGB 像素，调用方无需释放。
     * @param[out] timing 可选的等待和转色耗时，传 nullptr 时不记录。
     * @return 取得有效图像返回 true，等待超时或采集失败返回 false。
     * @note 下次 read() 会复用像素内存。若要跨帧保存，须在再次读取、重新打开
     *       或销毁 Camera 前复制像素，仅复制 image 结构体仍会引用同一块内存。
     */
    bool read(image_buffer_t &image, CameraFrameTiming *timing = nullptr);

    /**
     * @brief 在 read() 失败后区分等待超时和其他采集错误。
     * @return 上一次 poll 等待超时返回 true。
     */
    bool timed_out() const
    {
        return timed_out_;
    }

private:
    // 每个 Buffer 对应一个 V4L2 缓冲区索引。CPU 和 RGA 通过不同方式访问同一帧。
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
    RgbBuffer rgb_;
};
