#include "camera.h"

#include <fcntl.h>
#include <linux/videodev2.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <limits>

namespace {

// 重试被信号打断的 ioctl，其余错误交给调用方处理。
int camera_ioctl(int fd, unsigned long request, void* value)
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

}  // namespace

// 先停止采集，再解除 mmap 映射并关闭设备。
Camera::~Camera()
{
    if (streaming_) {
        camera_ioctl(fd_, VIDIOC_STREAMOFF, &type_);
    }
    for (const auto& buffer : buffers_) {
        munmap(buffer.address, buffer.size);
    }
    if (fd_ >= 0) {
        close(fd_);
    }
}

// 探测采集能力、协商 NV12、映射并入队缓冲区，最后启动采集。
bool Camera::open(const char* device)
{
    fd_ = ::open(device, O_RDWR | O_NONBLOCK | O_CLOEXEC);
    if (fd_ < 0) {
        std::perror(device);
        return false;
    }

    v4l2_capability capability{};
    if (camera_ioctl(fd_, VIDIOC_QUERYCAP, &capability) < 0) {
        std::perror("VIDIOC_QUERYCAP");
        return false;
    }
    const auto caps = capability.capabilities & V4L2_CAP_DEVICE_CAPS
                          ? capability.device_caps : capability.capabilities;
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

    const auto& single = format.fmt.pix;
    const auto& multi = format.fmt.pix_mp;
    const auto width = multiplanar_ ? multi.width : single.width;
    const auto height = multiplanar_ ? multi.height : single.height;
    const auto fourcc = multiplanar_ ? multi.pixelformat : single.pixelformat;
    const auto color_space = multiplanar_ ? multi.colorspace : single.colorspace;
    const auto ycbcr = multiplanar_ ? multi.ycbcr_enc : single.ycbcr_enc;
    const auto quantization = multiplanar_ ? multi.quantization : single.quantization;
    stride_ = multiplanar_ ? multi.plane_fmt[0].bytesperline : single.bytesperline;
    const std::size_t size = static_cast<std::size_t>(width) * height * 3;
    if (fourcc != V4L2_PIX_FMT_NV12 || (multiplanar_ && multi.num_planes != 1) ||
        width == 0 || height == 0 || width % 2 != 0 || height % 2 != 0 ||
        stride_ < width || size > std::numeric_limits<int>::max()) {
        std::fprintf(stderr, "%s did not negotiate a supported packed NV12 format\n", device);
        return false;
    }
    width_ = static_cast<int>(width);
    height_ = static_cast<int>(height);
    full_range_ = quantization == V4L2_QUANTIZATION_FULL_RANGE ||
                  (quantization == V4L2_QUANTIZATION_DEFAULT && color_space == V4L2_COLORSPACE_JPEG);
    bt709_ = ycbcr == V4L2_YCBCR_ENC_709 ||
             (ycbcr == V4L2_YCBCR_ENC_DEFAULT && color_space == V4L2_COLORSPACE_REC709);
    rgb_.resize(size);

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
        void* address = mmap(nullptr, length, PROT_READ | PROT_WRITE, MAP_SHARED, fd_, offset);
        if (address == MAP_FAILED) {
            std::perror("mmap");
            return false;
        }
        buffers_.push_back({address, length});
        if (camera_ioctl(fd_, VIDIOC_QBUF, &buffer) < 0) {
            std::perror("VIDIOC_QBUF");
            return false;
        }
    }
    if (camera_ioctl(fd_, VIDIOC_STREAMON, &type_) < 0) {
        std::perror("VIDIOC_STREAMON");
        return false;
    }
    streaming_ = true;
    std::printf("Camera %s: NV12 %dx%d (stride %zu)\n", device, width_, height_, stride_);
    return true;
}

// 等待并取出一帧，转换成 RGB 后把原始缓冲区归还给驱动。
// 输出借用 Camera 的 RGB 内存，下次取帧会覆盖其中的像素。
bool Camera::read(image_buffer_t& image, CameraFrameTiming* timing)
{
    using Clock = std::chrono::steady_clock;

    pollfd ready{fd_, POLLIN, 0};
    const auto wait_started = Clock::now();
    const int result = poll(&ready, 1, 3000);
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

    const auto& mapped = buffers_[buffer.index];
    const std::size_t offset = multiplanar_ ? plane.data_offset : 0;
    const std::size_t used = multiplanar_ ? plane.bytesused : buffer.bytesused;
    const std::size_t required = stride_ * (height_ + height_ / 2 - 1) + width_;
    const bool valid = !(buffer.flags & V4L2_BUF_FLAG_ERROR) &&
                       used <= mapped.size && offset <= used && used - offset >= required;
    if (valid) {
        const auto conversion_started = Clock::now();
        convert_rgb(static_cast<const unsigned char*>(mapped.address) + offset);
        if (timing) {
            timing->conversion = Clock::now() - conversion_started;
        }
    }
    if (camera_ioctl(fd_, VIDIOC_QBUF, &buffer) < 0) {
        std::perror("VIDIOC_QBUF");
        return false;
    }
    if (!valid) {
        std::fprintf(stderr, "Camera returned an incomplete NV12 frame\n");
        return false;
    }
    image = {width_, height_, width_, height_, IMAGE_FORMAT_RGB888, rgb_.data(),
             static_cast<int>(rgb_.size()), -1};
    return true;
}

// 按相机的行步长读取 NV12 的 Y 和 UV，写出紧密排列的 RGB。
// 每组 U、V 色度值由一个 2×2 像素块共享。
void Camera::convert_rgb(const unsigned char* nv12)
{
    const int y_scale = full_range_ ? 256 : 298;
    const int y_offset = full_range_ ? 0 : 16;
    const int red_v = bt709_ ? (full_range_ ? 403 : 459) : (full_range_ ? 359 : 409);
    const int green_u = bt709_ ? (full_range_ ? 48 : 55) : (full_range_ ? 88 : 100);
    const int green_v = bt709_ ? (full_range_ ? 120 : 136) : (full_range_ ? 183 : 208);
    const int blue_u = bt709_ ? (full_range_ ? 475 : 541) : (full_range_ ? 454 : 516);
    const auto* chroma = nv12 + stride_ * height_;
    auto* rgb = rgb_.data();

    for (int y = 0; y < height_; ++y) {
        const auto* y_row = nv12 + stride_ * y;
        const auto* uv_row = chroma + stride_ * (y / 2);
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
