/**
 * @brief 在主机验证相机 RGB 缓冲区的有效范围、页对齐和生命周期，无需 RGA 或摄像头。
 */
#include "rgb_buffer.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <type_traits>
#include <unistd.h>

namespace {

static_assert(!std::is_copy_constructible<RgbBuffer>::value, "RGB storage must have one owner");
static_assert(!std::is_copy_assignable<RgbBuffer>::value, "RGB storage must not be copied");

void check(bool ok, const char *message)
{
    if (!ok) {
        std::fprintf(stderr, "FAILED: %s\n", message);
        std::exit(1);
    }
}

void check_empty(RgbBuffer &buffer)
{
    check(buffer.size() == 0 && buffer.data() == nullptr, "empty buffer exposes pixels");
}

void check_frame(RgbBuffer &buffer, std::size_t bytes, std::size_t page)
{
    check(buffer.allocate(bytes), "cannot allocate RGB storage");
    auto *pixels = buffer.data();
    check(pixels != nullptr && buffer.size() == bytes, "incorrect pixel length");
    check(reinterpret_cast<std::uintptr_t>(pixels) % page == 0, "unaligned pixel address");

    // 写满有效区，再读回首尾，覆盖最后一个像素。ASan 构建还会检查实际分配边界。
    std::fill_n(pixels, bytes, 0x5a);
    check(pixels[0] == 0x5a && pixels[bytes - 1] == 0x5a, "pixel range mismatch");
    check(buffer.data() == pixels, "pixel address changed without allocation");
}

void test_reallocation(std::size_t page)
{
    RgbBuffer first, second;
    check_empty(first);
    check(!first.allocate(0), "accepted empty frame");
    check_empty(first);

    constexpr std::size_t frame_size = 1280u * 720u * 3u;
    check_frame(first, frame_size, page);
    auto *saved = first.data();
    saved[0] = 0x17;
    check_frame(second, frame_size, page);
    check(second.data() != saved && saved[0] == 0x17, "two cameras share pixel storage");
    second.clear();

    // 无效参数须在申请前拒绝，不能破坏原来的有效帧。
    const auto too_large = static_cast<std::size_t>(std::numeric_limits<int>::max()) + 1;
    check(!first.allocate(0) && !first.allocate(too_large) &&
              !first.allocate(std::numeric_limits<std::size_t>::max()),
          "accepted invalid size");
    check(first.data() == saved && first.size() == frame_size && saved[0] == 0x17,
          "failed allocation invalidated the previous frame");

    check_frame(first, page - 1, page);
    check_frame(first, page, page);
    check_frame(first, page + 1, page);
}

void test_repeated_open_close(std::size_t page)
{
    RgbBuffer buffer;
    for (int i = 0; i < 1000; ++i) {
        check_frame(buffer, page + i, page);
        buffer.clear();
        buffer.clear();
        check_empty(buffer);
    }
}

} // namespace

int main()
{
    const long page_size = ::sysconf(_SC_PAGESIZE);
    check(page_size > 1, "invalid system page size");
    const auto page = static_cast<std::size_t>(page_size);
    test_reallocation(page);
    test_repeated_open_close(page);
    std::puts("RgbBuffer tests passed");
}
