#pragma once

#include "common.h"
#include <gst/video/video.h>

#include <cstring>

/**
 * @brief 复制相机借出的紧密 RGB 图像，供异步编码使用。下一次读帧会覆盖相机内存。
 * @param[in] image 当前已画框的 RGB888 图像。
 * @param[in] info 由本路输出根据实际尺寸配置的 RGB 布局。
 * @return 成功时由调用方把缓冲区交给 appsrc 或释放，失败返回 nullptr。
 */
inline GstBuffer *copy_rgb_frame(const image_buffer_t &image, const GstVideoInfo &info)
{
    if (!image.virt_addr || image.format != IMAGE_FORMAT_RGB888 || image.width <= 0 ||
        image.height <= 0 || image.width != info.width || image.height != info.height ||
        image.size < 0 ||
        static_cast<std::size_t>(image.size) <
            static_cast<std::size_t>(image.width) * image.height * 3) {
        return nullptr;
    }
    auto *buffer = gst_buffer_new_allocate(nullptr, info.size, nullptr);
    GstMapInfo map{};
    if (!buffer || !gst_buffer_map(buffer, &map, GST_MAP_WRITE)) {
        if (buffer) {
            gst_buffer_unref(buffer);
        }
        return nullptr;
    }

    // 输入每行只有有效像素，GStreamer 的每行还可能包含对齐填充。
    const auto row_bytes = static_cast<std::size_t>(image.width) * 3;
    const auto stride = static_cast<std::size_t>(info.stride[0]);
    for (int row = 0; row < image.height; ++row) {
        std::memcpy(map.data + row * stride, image.virt_addr + row * row_bytes, row_bytes);
        std::memset(map.data + row * stride + row_bytes, 0, stride - row_bytes);
    }
    gst_buffer_unmap(buffer, &map);

    return buffer;
}
