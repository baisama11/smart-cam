#pragma once

#include "unique_fd.h"

#include <atomic>
#include <cstdint>

namespace net {

/**
 * @brief 创建非阻塞的 IPv4 监听套接字。
 * @param[in] address 主机字节序的绑定地址，例如 INADDR_ANY。
 * @param[in] port 主机字节序的端口号。
 * @return 成功时交出监听套接字的所有权，失败时返回空对象。
 */
UniqueFd listen_tcp(std::uint32_t address, std::uint16_t port);

/**
 * @brief 等待可用的客户端连接，空闲时定期检查退出标志。
 * @param[in] listener 借用主线程的监听套接字。
 * @param[in] stopping 服务退出标志。
 * @return 成功时交出已连接套接字的所有权。停止或监听出错时返回空对象。
 */
UniqueFd accept_client(const UniqueFd &listener, const std::atomic<bool> &stopping);

} // namespace net
