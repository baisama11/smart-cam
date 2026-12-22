#pragma once

#include <atomic>
#include <cstddef>
#include <string>

namespace http {

// 只保留相机路由和回放需要的字段。method 为空表示没有收到有效请求。
struct Request {
    std::string method;
    std::string path;
    std::string range;
};

/** @brief 一个连接处理一个请求，响应结束后由调用方关闭套接字。 */
class Connection {
public:
    /**
     * @param[in] fd 借用已连接的套接字，连接对象不负责关闭它。
     * @param[in] stopping 服务的退出标志，在连接使用期间必须有效。
     */
    Connection(int fd, const std::atomic<bool> &stopping) : fd_(fd), stopping_(stopping)
    {
    }

    // 只读取请求头。当前相机接口不消费请求体。
    Request read_request() const;

    // 发送完整的数据段，包括可能含有零字节的 JPEG 和录像数据。
    bool send_bytes(const void *data, std::size_t size) const;

    // 发送长度已知的网页、JSON 或无正文的状态响应。
    bool send_response(const char *status, const char *type = "text/plain",
                       const std::string &body = {}) const;

#ifdef ENABLE_RECORDING
    // 借用已打开的普通文件，支持 GET、HEAD 和单段 Range。文件仍由调用方关闭。
    bool send_file(int file_fd, const Request &request, const char *type) const;
#endif

private:
    bool read_header(std::string &data) const;

    const int fd_;
    const std::atomic<bool> &stopping_;
};

} // namespace http
