// 在本机回环地址使用临时端口，覆盖描述符所有权、跨线程发送和空闲退出。
#include "network/tcp.h"

#include <fcntl.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/time.h>

#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <thread>
#include <type_traits>
#include <utility>

namespace {

static_assert(!std::is_copy_constructible<UniqueFd>::value, "UniqueFd must be move-only");
static_assert(!std::is_copy_assignable<UniqueFd>::value, "UniqueFd must be move-only");
static_assert(std::is_nothrow_move_constructible<UniqueFd>::value, "move must not throw");

void check(bool ok, const char *name)
{
    if (!ok) {
        std::fprintf(stderr, "FAILED: %s\n", name);
        std::exit(1);
    }
}

bool is_closed(int fd)
{
    return fcntl(fd, F_GETFD) == -1 && errno == EBADF;
}

void test_ownership()
{
    UniqueFd target(open("/dev/null", O_RDONLY | O_CLOEXEC));
    int previous = target.get();
    check(previous >= 0, "open first file");
    int moved;
    {
        UniqueFd source(open("/dev/null", O_RDONLY | O_CLOEXEC));
        moved = source.get();
        check(moved >= 0, "open second file");
        UniqueFd owner(std::move(source));
        check(!source && owner.get() == moved, "move construction");
        target = std::move(owner);
        check(!owner && target.get() == moved && is_closed(previous), "move assignment");
        auto &alias = target;
        target = std::move(alias);
        check(target.get() == moved, "self move");
    }
    check(fcntl(moved, F_GETFD) >= 0, "moved-from objects leave fd open");
    target = UniqueFd{};
    check(!target && is_closed(moved), "release existing descriptor");
}

void send_and_close(UniqueFd socket)
{
    check(send(socket.get(), "x", 1, MSG_NOSIGNAL) == 1, "send from worker");
}

void test_listener()
{
    const auto listener = net::listen_tcp(INADDR_LOOPBACK, 0);
    check(listener.get() >= 0, "listen");
    check((fcntl(listener.get(), F_GETFL) & O_NONBLOCK) != 0, "nonblocking listener");
    sockaddr_in addr{};
    socklen_t size = sizeof(addr);
    check(getsockname(listener.get(), reinterpret_cast<sockaddr *>(&addr), &size) == 0,
          "listener address");

    std::atomic<bool> stopping{false};
    for (int i = 0; i < 32; ++i) {
        UniqueFd peer(socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0));
        check(connect(peer.get(), reinterpret_cast<sockaddr *>(&addr), size) == 0, "connect");
        auto client = net::accept_client(listener, stopping);
        const int number = client.get();
        check(number >= 0 && (fcntl(number, F_GETFD) & FD_CLOEXEC) != 0, "accept close-on-exec");
        timeval timeout{};
        socklen_t length = sizeof(timeout);
        check(getsockopt(number, SOL_SOCKET, SO_SNDTIMEO, &timeout, &length) == 0 &&
                  timeout.tv_sec == 2,
              "send timeout");

        std::thread worker(send_and_close, std::move(client));
        worker.join();
        check(!client && is_closed(number), "worker closes descriptor");
        char byte;
        check(recv(peer.get(), &byte, 1, 0) == 1 && byte == 'x', "receive byte");
        check(recv(peer.get(), &byte, 1, 0) == 0, "peer sees EOF");
    }

    // 没有客户端连接时，主循环也要能够退出。
    std::thread stop([&stopping] {
        std::this_thread::sleep_for(std::chrono::milliseconds(30));
        stopping.store(true);
    });
    const auto client = net::accept_client(listener, stopping);
    check(!client && stopping.load(), "stop idle listener");
    stop.join();
}

} // namespace

int main()
{
    test_ownership();
    test_listener();
    std::puts("UniqueFd and TCP listener tests passed");
}
