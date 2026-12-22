/**
 * @file
 * @brief 相机的 HTTP/1.x 请求头接收、解析和响应发送。这里不依赖相机、模型或录像器。
 */
#include "http.h"

#include <poll.h>
#include <strings.h>
#include <sys/socket.h>

#include <algorithm>
#include <cerrno>
#include <chrono>

namespace http {
namespace {

using Clock = std::chrono::steady_clock;
constexpr std::size_t kMaxHeaderBytes = 8192;
constexpr int kIdleTimeoutMs = 2000;
constexpr int kHeaderTimeoutMs = 3000;

// 只在第一行内找分隔符，避免把后面 Host 等字段中的空格当成请求行的一部分。
Request parse_request_line(const std::string &line)
{
    const auto first_space = line.find(' ');
    if (first_space == std::string::npos || first_space == 0) {
        return {};
    }
    const auto second_space = line.find(' ', first_space + 1);
    if (second_space == std::string::npos || second_space == first_space + 1) {
        return {};
    }

    const auto version = line.substr(second_space + 1);
    if (version != "HTTP/1.0" && version != "HTTP/1.1") {
        return {};
    }
    const auto target = line.substr(first_space + 1, second_space - first_space - 1);
    if (target.front() != '/') {
        return {};
    }

    Request request;
    request.method = line.substr(0, first_space);
    // 预览重连时网页会附加时间戳，路由只需要问号前面的路径。
    request.path = target.substr(0, target.find('?'));
    return request;
}

// 逐行读取回放需要的 Range 字段，遇到空行就停止，避免读到请求体中的同名文本。
std::string parse_range_header(const std::string &data, std::size_t start)
{
    while (start < data.size()) {
        const auto end = data.find("\r\n", start);
        if (end == std::string::npos || end == start) {
            break;
        }
        if (end - start >= 6 && strncasecmp(data.c_str() + start, "Range:", 6) == 0) {
            const auto value = data.find_first_not_of(" \t", start + 6);
            if (value >= end) {
                return {};
            }
            const auto last = data.find_last_not_of(" \t", end - 1);
            return data.substr(value, last - value + 1);
        }
        start = end + 2;
    }
    return {};
}

} // namespace

// 空闲和总时长分别受限。每次等待前重新计算预算，避免最后一次 recv 拖过截止时间。
bool Connection::read_header(std::string &data) const
{
    const auto deadline = Clock::now() + std::chrono::milliseconds(kHeaderTimeoutMs);
    char chunk[1024];
    while (!stopping_.load() && data.size() < kMaxHeaderBytes) {
        const auto left =
            std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now()).count();
        if (left <= 0) {
            return false;
        }
        pollfd socket{fd_, POLLIN, 0};
        const auto ready = poll(&socket, 1, std::min(kIdleTimeoutMs, static_cast<int>(left)));
        if (ready < 0 && errno == EINTR) {
            continue;
        }
        if (ready <= 0 || stopping_.load()) {
            return false;
        }

        const auto previous = data.size();
        const auto capacity = std::min(sizeof(chunk), kMaxHeaderBytes - previous);
        const auto n = recv(fd_, chunk, capacity, MSG_DONTWAIT);
        if (n < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)) {
            continue;
        }
        if (n <= 0) {
            return false;
        }
        data.append(chunk, static_cast<std::size_t>(n));
        // 结束标志最多有 3 个字节留在上一段中。上限包含末尾的四个字节。
        const auto from = previous > 3 ? previous - 3 : 0;
        if (data.find("\r\n\r\n", from) != std::string::npos) {
            return true;
        }
    }
    return false;
}

Request Connection::read_request() const
{
    std::string data;
    if (!read_header(data)) {
        return {};
    }

    const auto line_end = data.find("\r\n");
    auto request = parse_request_line(data.substr(0, line_end));
    if (!request.method.empty()) {
        request.range = parse_range_header(data, line_end + 2);
    }
    return request;
}

bool Connection::send_bytes(const void *data, std::size_t size) const
{
    const auto *bytes = static_cast<const char *>(data);
    while (size > 0 && !stopping_.load()) {
        const auto sent = send(fd_, bytes, size, MSG_NOSIGNAL);
        if (sent < 0 && errno == EINTR) {
            continue;
        }
        if (sent <= 0) {
            return false;
        }
        bytes += sent;
        size -= static_cast<std::size_t>(sent);
    }
    return size == 0;
}

bool Connection::send_response(const char *status, const char *type, const std::string &body) const
{
    const auto header =
        std::string("HTTP/1.1 ") + status +
        "\r\nConnection: close\r\nCache-Control: no-store\r\nContent-Type: " + type +
        "\r\nContent-Length: " + std::to_string(body.size()) + "\r\n\r\n";
    return send_bytes(header.data(), header.size()) && send_bytes(body.data(), body.size());
}

} // namespace http
