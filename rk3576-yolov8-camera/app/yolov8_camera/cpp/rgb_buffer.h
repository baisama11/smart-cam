#pragma once

#include <cstddef>
#include <limits>
#include <memory>
#include <new>
#include <unistd.h>
#include <vector>

/**
 * @brief 持有一帧紧密排列的 RGB888 像素，首地址按系统页对齐，两侧各留至少一页。
 * 预留区属于同一个容器，不计入图像长度。它们是可访问的普通内存。
 */
class RgbBuffer {
public:
    RgbBuffer() = default;
    RgbBuffer(const RgbBuffer &) = delete;
    RgbBuffer &operator=(const RgbBuffer &) = delete;

    /**
     * @brief 开流时一次性分配。重新分配前，调用方须先释放引用旧地址的 RGA 句柄。
     * @param[in] bytes 有效 RGB 像素的总字节数，须能传给使用 int 长度的图像接口。
     * @return 成功后可反复借用像素。失败返回 false 并保留原有缓冲区。
     */
    bool allocate(std::size_t bytes)
    {
        if (bytes == 0 || bytes > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
            return false;
        }
        const long page_size = ::sysconf(_SC_PAGESIZE);
        if (page_size <= 0) {
            return false;
        }
        const auto page = static_cast<std::size_t>(page_size);
        if ((page & (page - 1)) != 0 || bytes > storage_.max_size() ||
            page > (storage_.max_size() - bytes) / 3) {
            return false;
        }

        // 首尾各预留一页，中间再留一页供 std::align 向上调整像素起点。
        std::vector<unsigned char> next;
        try {
            next.resize(bytes + 3 * page);
        } catch (const std::bad_alloc &) {
            return false;
        }
        void *pixels = next.data() + page;
        std::size_t space = next.size() - 2 * page;
        if (!std::align(page, bytes, pixels, space)) {
            return false;
        }
        offset_ = static_cast<unsigned char *>(pixels) - next.data();
        storage_.swap(next);
        size_ = bytes;
        return true;
    }

    /** @brief 借出首像素地址，未分配时返回 nullptr。清空或重新分配成功后旧地址失效。 */
    unsigned char *data()
    {
        return size_ ? storage_.data() + offset_ : nullptr;
    }

    /** @brief 有效像素字节数，供 RGA 导入和 image_buffer_t 共用。 */
    std::size_t size() const
    {
        return size_;
    }

    /** @brief 所有借用结束后释放底层内存，可重复调用。 */
    void clear()
    {
        std::vector<unsigned char>().swap(storage_);
        offset_ = 0;
        size_ = 0;
    }

private:
    std::vector<unsigned char> storage_;
    std::size_t offset_ = 0;
    std::size_t size_ = 0;
};
