/**
 * @file
 * @brief 为录像回放提供普通文件和单段字节范围的 HTTP 响应。文件由业务层选择并打开。
 */
#include "http.h"

#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <cstdlib>

namespace http {
namespace {

bool parse_number(const std::string &value, std::uint64_t &number)
{
    if (value.empty() || value.find_first_not_of("0123456789") != std::string::npos) {
        return false;
    }
    errno = 0;
    number = std::strtoull(value.c_str(), nullptr, 10);
    return errno != ERANGE;
}

// 支持浏览器回放时常用的单段 Range 请求，包括从指定位置到文件末尾。
bool parse_range(const std::string &range, std::uint64_t size, std::uint64_t &first,
                 std::uint64_t &last)
{
    const auto dash = range.find('-', 6);
    if (range.compare(0, 6, "bytes=") != 0 || dash == std::string::npos) {
        return false;
    }
    const auto start = range.substr(6, dash - 6);
    const auto end = range.substr(dash + 1);
    if (start.empty()) {
        std::uint64_t length = 0;
        if (!parse_number(end, length) || length == 0) {
            return false;
        }
        first = size - std::min(size, length);
        return true;
    }
    if (!parse_number(start, first) || first >= size) {
        return false;
    }
    if (!end.empty()) {
        std::uint64_t limit = 0;
        if (!parse_number(end, limit) || limit < first) {
            return false;
        }
        last = std::min(last, limit);
    }
    return true;
}

} // namespace

bool Connection::send_file(int file_fd, const Request &request, const char *type) const
{
    struct stat info {};
    if (file_fd < 0 || fstat(file_fd, &info) < 0 || !S_ISREG(info.st_mode) || info.st_size <= 0) {
        return send_response("404 Not Found");
    }

    const auto size = static_cast<std::uint64_t>(info.st_size);
    std::uint64_t first = 0;
    std::uint64_t last = size - 1;
    std::string content_range;
    if (!request.range.empty()) {
        if (!parse_range(request.range, size, first, last)) {
            const auto header = "HTTP/1.1 416 Range Not Satisfiable\r\nConnection: close\r\n"
                                "Content-Length: 0\r\nContent-Range: bytes */" +
                                std::to_string(size) + "\r\n\r\n";
            return send_bytes(header.data(), header.size());
        }
        content_range = "Content-Range: bytes " + std::to_string(first) + "-" +
                        std::to_string(last) + "/" + std::to_string(size) + "\r\n";
    }

    std::uint64_t remaining = last - first + 1;
    const auto status = content_range.empty() ? "200 OK" : "206 Partial Content";
    const auto header = std::string("HTTP/1.1 ") + status +
                        "\r\nConnection: close\r\nContent-Type: " + type +
                        "\r\nAccept-Ranges: bytes\r\nContent-Length: " + std::to_string(remaining) +
                        "\r\n" + content_range + "\r\n";
    if (!send_bytes(header.data(), header.size())) {
        return false;
    }
    // HEAD 与 GET 的响应头一致，但不能发送文件内容。
    if (request.method == "HEAD") {
        return true;
    }

    char chunk[65536];
    auto offset = static_cast<off_t>(first);
    while (remaining > 0 && !stopping_.load()) {
        const auto count =
            pread(file_fd, chunk, std::min<std::uint64_t>(remaining, sizeof(chunk)), offset);
        if (count < 0 && errno == EINTR) {
            continue;
        }
        if (count <= 0 || !send_bytes(chunk, static_cast<std::size_t>(count))) {
            return false;
        }
        offset += count;
        remaining -= static_cast<std::uint64_t>(count);
    }
    return remaining == 0;
}

} // namespace http
