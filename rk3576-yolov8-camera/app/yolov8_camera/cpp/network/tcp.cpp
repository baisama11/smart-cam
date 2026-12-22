#include "tcp.h"

#include <arpa/inet.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/time.h>

#include <cerrno>
#include <cstdio>

namespace net {

UniqueFd listen_tcp(std::uint32_t address, std::uint16_t port)
{
    UniqueFd listener(socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0));
    if (!listener) {
        std::perror("socket");
        return {};
    }
    const int reuse = 1;
    if (setsockopt(listener.get(), SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse)) < 0) {
        std::perror("setsockopt reuse address");
        return {};
    }

    sockaddr_in local{};
    local.sin_family = AF_INET;
    local.sin_addr.s_addr = htonl(address);
    local.sin_port = htons(port);
    if (bind(listener.get(), reinterpret_cast<sockaddr *>(&local), sizeof(local)) < 0) {
        std::perror("bind TCP listener");
        return {};
    }
    if (listen(listener.get(), 4) < 0) {
        std::perror("listen TCP listener");
        return {};
    }
    return listener;
}

UniqueFd accept_client(const UniqueFd &listener, const std::atomic<bool> &stopping)
{
    constexpr int kPollTimeoutMs = 200;
    while (listener && !stopping.load()) {
        pollfd readable{listener.get(), POLLIN, 0};
        const int ready = poll(&readable, 1, kPollTimeoutMs);
        if (ready == 0 || (ready < 0 && errno == EINTR)) {
            continue;
        }
        if (ready < 0) {
            std::perror("poll TCP listener");
            return {};
        }
        if (stopping.load()) {
            return {};
        }

        // 监听端非阻塞。已连接套接字使用阻塞发送，限制慢客户端占用线程的时间。
        UniqueFd client(accept4(listener.get(), nullptr, nullptr, SOCK_CLOEXEC));
        if (!client) {
            if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) {
                continue;
            }
            std::perror("accept");
            return {};
        }
        const timeval timeout{2, 0};
        if (setsockopt(client.get(), SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout)) < 0) {
            std::perror("setsockopt send timeout");
            continue; // 只关闭当前连接，继续等待下一个客户端。
        }
        return client;
    }
    return {};
}

} // namespace net
