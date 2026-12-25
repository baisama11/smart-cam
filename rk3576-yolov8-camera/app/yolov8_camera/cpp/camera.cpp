/**
 * @file
 * @brief 通过 V4L2 采集 NV12，优先用 RGA 转成检测器可读的 RGB。
 * Camera::open 准备一组驱动缓冲区，Camera::read 轮流取回、转换和归还这些缓冲区。
 */
#include "camera.h"

#include "im2d.h"

#include <fcntl.h>
#include <linux/videodev2.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>

namespace {

// 重试被信号打断的 ioctl，其余错误交给调用方处理。
int camera_ioctl(int fd, unsigned long request, void *value)
{
    int result;
    do {
        result = ioctl(fd, request, value);
    } while (result < 0 && errno == EINTR);
    return result;
}

// 把定点颜色计算结果缩回 8 位，并限制到 0～255。
unsigned char rgb_channel(int value)
{
    return static_cast<unsigned char>(std::min(255, std::max(0, value >> 8)));
}

} // namespace

Camera::~Camera()
{
    close();
}

// 先停流并释放 RGA 句柄，再解除映射、关闭设备。open() 中途失败时也能清理。
void Camera::close()
{
    if (streaming_) {
        camera_ioctl(fd_, VIDIOC_STREAMOFF, &type_);
    }
    release_rga_conversion();
    for (const auto &buffer : buffers_) {
        munmap(buffer.address, buffer.size);
    }
    buffers_.clear();
    if (fd_ >= 0) {
        ::close(fd_);
        fd_ = -1;
    }
    // 只有关闭采集流才释放像素存储。单独释放 RGA 句柄后，CPU 还可能继续写入。
    rgb_.clear();
    streaming_ = false;
    timed_out_ = false;
    rga_reported_ = false;
}

bool Camera::open(const char *device)
{
    close();
    fd_ = ::open(device, O_RDWR | O_NONBLOCK | O_CLOEXEC);
    if (fd_ < 0) {
        std::perror(device);
        return false;
    }

    // 先确认当前节点支持流式采集，再选择单平面或多平面接口。
    v4l2_capability capability{};
    if (camera_ioctl(fd_, VIDIOC_QUERYCAP, &capability) < 0) {
        std::perror("VIDIOC_QUERYCAP");
        return false;
    }
    const auto caps = capability.capabilities & V4L2_CAP_DEVICE_CAPS ? capability.device_caps
                                                                     : capability.capabilities;
    multiplanar_ = (caps & V4L2_CAP_VIDEO_CAPTURE_MPLANE) != 0;
    if (!(caps & V4L2_CAP_STREAMING) || (!multiplanar_ && !(caps & V4L2_CAP_VIDEO_CAPTURE))) {
        std::fprintf(stderr, "%s does not support V4L2 streaming capture\n", device);
        return false;
    }
    type_ = multiplanar_ ? V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE : V4L2_BUF_TYPE_VIDEO_CAPTURE;

    v4l2_format format{};
    format.type = type_;
    if (multiplanar_) {
        format.fmt.pix_mp.width = 1280;
        format.fmt.pix_mp.height = 720;
        format.fmt.pix_mp.pixelformat = V4L2_PIX_FMT_NV12;
        format.fmt.pix_mp.field = V4L2_FIELD_NONE;
    } else {
        format.fmt.pix.width = 1280;
        format.fmt.pix.height = 720;
        format.fmt.pix.pixelformat = V4L2_PIX_FMT_NV12;
        format.fmt.pix.field = V4L2_FIELD_NONE;
    }
    if (camera_ioctl(fd_, VIDIOC_S_FMT, &format) < 0) {
        std::perror("VIDIOC_S_FMT (NV12)");
        return false;
    }

    // 驱动可能调整请求的 1280×720。按返回格式分配 RGB 内存，按实际行跨度读 NV12。
    const auto &single = format.fmt.pix;
    const auto &multi = format.fmt.pix_mp;
    const auto width = multiplanar_ ? multi.width : single.width;
    const auto height = multiplanar_ ? multi.height : single.height;
    const auto fourcc = multiplanar_ ? multi.pixelformat : single.pixelformat;
    const auto color_space = multiplanar_ ? multi.colorspace : single.colorspace;
    const auto ycbcr = multiplanar_ ? multi.ycbcr_enc : single.ycbcr_enc;
    const auto quantization = multiplanar_ ? multi.quantization : single.quantization;
    stride_ = multiplanar_ ? multi.plane_fmt[0].bytesperline : single.bytesperline;
    // 图像接口使用 int 长度，先校验乘法上限，再计算有效字节数。
    constexpr std::size_t kMaxBytes = std::numeric_limits<int>::max();
    if (fourcc != V4L2_PIX_FMT_NV12 || (multiplanar_ && multi.num_planes != 1) || width == 0 ||
        height == 0 || width % 2 != 0 || height % 2 != 0 || stride_ < width ||
        width > kMaxBytes / 3 / height) {
        std::fprintf(stderr, "%s did not negotiate a supported packed NV12 format\n", device);
        return false;
    }
    width_ = static_cast<int>(width);
    height_ = static_cast<int>(height);
    full_range_ =
        quantization == V4L2_QUANTIZATION_FULL_RANGE ||
        (quantization == V4L2_QUANTIZATION_DEFAULT && color_space == V4L2_COLORSPACE_JPEG);
    bt709_ = ycbcr == V4L2_YCBCR_ENC_709 ||
             (ycbcr == V4L2_YCBCR_ENC_DEFAULT && color_space == V4L2_COLORSPACE_REC709);
    const std::size_t bytes = static_cast<std::size_t>(width) * height * 3;
    if (!rgb_.allocate(bytes)) {
        std::fprintf(stderr, "Cannot allocate page-aligned RGB buffer (%zu bytes)\n", bytes);
        close();
        return false;
    }

    // 申请 4 个缓冲区。驱动通过 request.count 返回实际可用数量。
    v4l2_requestbuffers request{};
    request.count = 4;
    request.type = type_;
    request.memory = V4L2_MEMORY_MMAP;
    if (camera_ioctl(fd_, VIDIOC_REQBUFS, &request) < 0) {
        std::perror("VIDIOC_REQBUFS");
        return false;
    }
    if (request.count == 0) {
        std::fprintf(stderr, "%s returned no capture buffers\n", device);
        return false;
    }
    // 逐个查询和映射缓冲区，再用 QBUF 把空缓冲区交给驱动，全部就绪后开流。
    buffers_.reserve(request.count);
    for (unsigned int i = 0; i < request.count; ++i) {
        v4l2_plane plane{};
        v4l2_buffer buffer{};
        buffer.index = i;
        buffer.type = type_;
        buffer.memory = V4L2_MEMORY_MMAP;
        if (multiplanar_) {
            buffer.length = 1;
            buffer.m.planes = &plane;
        }
        if (camera_ioctl(fd_, VIDIOC_QUERYBUF, &buffer) < 0) {
            std::perror("VIDIOC_QUERYBUF");
            return false;
        }
        const auto length = multiplanar_ ? plane.length : buffer.length;
        const auto offset = multiplanar_ ? plane.m.mem_offset : buffer.m.offset;
        void *address = mmap(nullptr, length, PROT_READ | PROT_WRITE, MAP_SHARED, fd_, offset);
        if (address == MAP_FAILED) {
            std::perror("mmap");
            return false;
        }
        buffers_.push_back({address, length, -1, 0});
        if (camera_ioctl(fd_, VIDIOC_QBUF, &buffer) < 0) {
            std::perror("VIDIOC_QBUF");
            return false;
        }
    }
    init_rga_conversion();
    if (camera_ioctl(fd_, VIDIOC_STREAMON, &type_) < 0) {
        std::perror("VIDIOC_STREAMON");
        return false;
    }
    streaming_ = true;
    std::printf("Camera %s: NV12 %dx%d (stride %zu)\n", device, width_, height_, stride_);
    return true;
}

bool Camera::read(image_buffer_t &image, CameraFrameTiming *timing)
{
    using Clock = std::chrono::steady_clock;

    // poll 最多等待 3 秒。就绪后由 DQBUF 取回已填好图像的缓冲区索引。
    pollfd ready{fd_, POLLIN, 0};
    const auto wait_started = Clock::now();
    const int result = poll(&ready, 1, 3000);
    timed_out_ = result == 0;
    if (timing) {
        timing->wait = Clock::now() - wait_started;
    }
    if (result <= 0 || !(ready.revents & POLLIN)) {
        if (result == 0) {
            std::fprintf(stderr, "Timed out waiting for a camera frame\n");
        } else if (result < 0 && errno != EINTR) {
            std::perror("poll camera");
        }
        return false;
    }

    v4l2_plane plane{};
    v4l2_buffer buffer{};
    buffer.type = type_;
    buffer.memory = V4L2_MEMORY_MMAP;
    if (multiplanar_) {
        buffer.length = 1;
        buffer.m.planes = &plane;
    }
    if (camera_ioctl(fd_, VIDIOC_DQBUF, &buffer) < 0) {
        std::perror("VIDIOC_DQBUF");
        return false;
    }
    if (buffer.index >= buffers_.size()) {
        std::fprintf(stderr, "Camera returned an invalid buffer index\n");
        return false;
    }

    const auto &mapped = buffers_[buffer.index];
    const std::size_t offset = multiplanar_ ? plane.data_offset : 0;
    const std::size_t used = multiplanar_ ? plane.bytesused : buffer.bytesused;
    // NV12 有 height_ 行亮度和 height_ / 2 行色度。末行只需覆盖有效像素。
    const std::size_t required = stride_ * (height_ + height_ / 2 - 1) + width_;
    const bool valid = !(buffer.flags & V4L2_BUF_FLAG_ERROR) && used <= mapped.size &&
                       offset <= used && used - offset >= required;
    if (valid) {
        const auto conversion_started = Clock::now();
        convert_rgb(mapped, offset);
        if (timing) {
            timing->conversion = Clock::now() - conversion_started;
        }
    }
    // 即使本帧不完整也要归还缓冲区。QBUF 后驱动可覆盖 NV12，后续只访问 rgb_。
    if (camera_ioctl(fd_, VIDIOC_QBUF, &buffer) < 0) {
        std::perror("VIDIOC_QBUF");
        return false;
    }
    if (!valid) {
        std::fprintf(stderr, "Camera returned an incomplete NV12 frame\n");
        return false;
    }
    image = {width_,
             height_,
             width_,
             height_,
             IMAGE_FORMAT_RGB888,
             rgb_.data(),
             static_cast<int>(rgb_.size()),
             -1};
    return true;
}

/**
 * @brief 为 RGA 准备可重复使用的 NV12 输入和 RGB 输出缓冲区。
 *
 * 采集缓冲区通过 VIDIOC_EXPBUF 导出为 DMA-BUF。所有缓冲区在开流前
 * 导入一次。导出或导入失败时释放已取得的资源，继续使用 CPU 转色。
 */
void Camera::init_rga_conversion()
{
    const char *mode = std::getenv("YOLOV8_COLOR_CONVERT");
    if (mode && std::strcmp(mode, "cpu") == 0) {
        std::printf("[camera] NV12 -> RGB: CPU (YOLOV8_COLOR_CONVERT=cpu)\n");
        return;
    }
    if (bt709_ && full_range_) {
        std::fprintf(stderr, "[camera] NV12 -> RGB: CPU (BT.709 full-range input)\n");
        return;
    }
    if (stride_ > std::numeric_limits<int>::max()) {
        std::fprintf(stderr, "[camera] NV12 -> RGB: CPU (stride too large for RGA)\n");
        return;
    }

    // 只注册像素区。导入后保持地址不变，运行时回退到 CPU 也复用这块内存。
    rga_rgb_handle_ = importbuffer_virtualaddr(rgb_.data(), static_cast<int>(rgb_.size()));
    if (!rga_rgb_handle_) {
        std::fprintf(stderr, "[camera] NV12 -> RGB: CPU (cannot import RGB buffer into RGA)\n");
        return;
    }
    for (std::size_t index = 0; index < buffers_.size(); ++index) {
        auto &buffer = buffers_[index];
        if (buffer.size > std::numeric_limits<int>::max()) {
            std::fprintf(stderr, "[camera] NV12 -> RGB: CPU (capture buffer too large for RGA)\n");
            release_rga_conversion();
            return;
        }

        v4l2_exportbuffer exported{};
        exported.type = type_;
        exported.index = static_cast<unsigned int>(index);
        exported.flags = O_CLOEXEC | O_RDONLY;
        if (camera_ioctl(fd_, VIDIOC_EXPBUF, &exported) < 0) {
            std::perror("[camera] VIDIOC_EXPBUF, falling back to CPU conversion");
            release_rga_conversion();
            return;
        }
        buffer.dma_fd = exported.fd;
        buffer.rga_handle = importbuffer_fd(buffer.dma_fd, static_cast<int>(buffer.size));
        if (!buffer.rga_handle) {
            std::fprintf(stderr,
                         "[camera] NV12 -> RGB: CPU (cannot import capture DMA-BUF into RGA)\n");
            release_rga_conversion();
            return;
        }
    }
}

/**
 * @brief 释放转色占用的 RGA 句柄和采集 DMA-BUF 文件描述符。
 *
 * 可清理初始化到一半的资源。先释放 RGA 句柄，再关闭对应的文件描述符。
 */
void Camera::release_rga_conversion()
{
    if (rga_rgb_handle_) {
        releasebuffer_handle(rga_rgb_handle_);
        rga_rgb_handle_ = 0;
    }
    for (auto &buffer : buffers_) {
        if (buffer.rga_handle) {
            releasebuffer_handle(buffer.rga_handle);
            buffer.rga_handle = 0;
        }
        if (buffer.dma_fd >= 0) {
            ::close(buffer.dma_fd);
            buffer.dma_fd = -1;
        }
    }
}

/**
 * @brief 同步调用 RGA，把一帧 NV12 转成紧密排列的 RGB888。
 *
 * @param[in] buffer 已从 V4L2 取出且数据起点与 DMA-BUF 起点一致的帧。
 * @return 转色完成返回 true，RGA 报错时返回 false。
 */
bool Camera::convert_rgb_rga(const Buffer &buffer)
{
    const rga_buffer_t source =
        wrapbuffer_handle(buffer.rga_handle, width_, height_, RK_FORMAT_YCbCr_420_SP,
                          static_cast<int>(stride_), height_);
    const rga_buffer_t destination =
        wrapbuffer_handle(rga_rgb_handle_, width_, height_, RK_FORMAT_RGB_888);

    int mode = IM_YUV_TO_RGB_BT601_LIMIT;
    if (bt709_) {
        mode = IM_YUV_TO_RGB_BT709_LIMIT;
    } else if (full_range_) {
        mode = IM_YUV_TO_RGB_BT601_FULL;
    }
    const IM_STATUS result =
        imcvtcolor(source, destination, source.format, destination.format, mode, 1);
    if (result != IM_STATUS_SUCCESS) {
        std::fprintf(stderr, "[camera] RGA conversion failed, falling back to CPU: %s\n",
                     imStrError(result));
        return false;
    }
    return true;
}

/**
 * @brief 优先用 RGA 转色，硬件不可用时用 CPU 转色。
 *
 * @param[in] buffer 已从 V4L2 取出的 NV12 缓冲区。
 * @param[in] offset 帧数据相对于缓冲区起点的字节偏移。
 */
void Camera::convert_rgb(const Buffer &buffer, std::size_t offset)
{
    if (rga_rgb_handle_) {
        if (offset == 0 && convert_rgb_rga(buffer)) {
            if (!rga_reported_) {
                std::printf("[camera] NV12 -> RGB: RGA\n");
                rga_reported_ = true;
            }
            return;
        }
        if (offset != 0) {
            std::fprintf(stderr, "[camera] NV12 -> RGB: CPU (capture buffer has a data offset)\n");
        }
        // RGA 按缓冲区起点读数据。存在偏移或硬件转换失败时，本次开流余下帧改用 CPU。
        release_rga_conversion();
    }
    convert_rgb_cpu(static_cast<const unsigned char *>(buffer.address) + offset);
}

/**
 * @brief 逐像素用 CPU 把 NV12 转成紧密排列的 RGB888。
 *
 * 每组 U、V 色度值由一个 2×2 像素块共享，输出写入 Camera 的 RGB 缓冲区。
 * @param[in] nv12 当前帧的 NV12 数据起点。
 */
void Camera::convert_rgb_cpu(const unsigned char *nv12)
{
    const int y_scale = full_range_ ? 256 : 298;
    const int y_offset = full_range_ ? 0 : 16;
    const int red_v = bt709_ ? (full_range_ ? 403 : 459) : (full_range_ ? 359 : 409);
    const int green_u = bt709_ ? (full_range_ ? 48 : 55) : (full_range_ ? 88 : 100);
    const int green_v = bt709_ ? (full_range_ ? 120 : 136) : (full_range_ ? 183 : 208);
    const int blue_u = bt709_ ? (full_range_ ? 475 : 541) : (full_range_ ? 454 : 516);
    const auto *chroma = nv12 + stride_ * height_;
    auto *rgb = rgb_.data();

    for (int y = 0; y < height_; ++y) {
        const auto *y_row = nv12 + stride_ * y;
        const auto *uv_row = chroma + stride_ * (y / 2);
        for (int x = 0; x < width_; x += 2) {
            const int u = uv_row[x] - 128;
            const int v = uv_row[x + 1] - 128;
            const int r = red_v * v;
            const int g = -green_u * u - green_v * v;
            const int b = blue_u * u;
            for (int pixel = 0; pixel < 2; ++pixel) {
                const int luminance = y_scale * (y_row[x + pixel] - y_offset) + 128;
                *rgb++ = rgb_channel(luminance + r);
                *rgb++ = rgb_channel(luminance + g);
                *rgb++ = rgb_channel(luminance + b);
            }
        }
    }
}
