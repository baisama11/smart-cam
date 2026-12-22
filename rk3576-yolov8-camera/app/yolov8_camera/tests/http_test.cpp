// 本地 socketpair 回归测试，编译方法见 app/yolov8_camera/README.md。
#include "network/http.h"

#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <string>

namespace {

std::atomic<bool> stopping{false};

void check(bool ok, const char *name)
{
    if (!ok) {
        std::fprintf(stderr, "FAILED: %s\n", name);
        std::exit(1);
    }
}

// 不依赖开发板或 TCP 端口，两端分别扮演浏览器和相机。
struct SocketPair {
    int fd[2];

    SocketPair()
    {
        check(socketpair(AF_UNIX, SOCK_STREAM, 0, fd) == 0, "socketpair");
    }

    ~SocketPair()
    {
        close(fd[0]);
        close(fd[1]);
    }

    SocketPair(const SocketPair &) = delete;
    SocketPair &operator=(const SocketPair &) = delete;

    std::string response() const
    {
        check(shutdown(fd[1], SHUT_WR) == 0, "shutdown");
        std::string result;
        char buffer[256];
        for (;;) {
            const auto n = recv(fd[0], buffer, sizeof(buffer), 0);
            check(n >= 0, "recv");
            if (n == 0) {
                return result;
            }
            result.append(buffer, static_cast<std::size_t>(n));
        }
    }
};

http::Request receive(const std::string &input)
{
    SocketPair pair;
    const http::Connection browser(pair.fd[0], stopping);
    check(browser.send_bytes(input.data(), input.size()), "send request");
    check(shutdown(pair.fd[0], SHUT_WR) == 0, "end request");
    return http::Connection(pair.fd[1], stopping).read_request();
}

std::string padded_header(std::size_t size)
{
    const std::string start = "GET / HTTP/1.1\r\nX-Test: ";
    return start + std::string(size - start.size() - 4, 'x') + "\r\n\r\n";
}

void test_requests()
{
    const auto stream = receive("GET /stream.mjpg?123 HTTP/1.1\r\nHost: cam\r\n\r\n");
    check(stream.method == "GET" && stream.path == "/stream.mjpg", "preview reconnect");
    const auto record = receive("POST /record HTTP/1.1\r\n\r\n");
    check(record.method == "POST" && record.path == "/record", "record without a body");
    const auto clip = receive("HEAD /recordings/1.mp4 HTTP/1.0\r\nrAnGe:\t bytes=1-3 \t\r\n\r\n");
    check(clip.method == "HEAD" && clip.range == "bytes=1-3", "case and whitespace of Range");
    check(receive("GET / HTTP/1.1\r\n\r\nRange: bytes=0-2\r\n").range.empty(),
          "stop at blank line");
    check(receive("GET /\r\nHost: cam\r\n\r\n").method.empty(), "invalid request line");
    check(receive("GET / HTTP/1.1\r\nHost: cam\r\n").method.empty(), "incomplete header");
    check(receive(padded_header(1026)).path == "/", "delimiter split across two reads");
    check(receive(padded_header(8192)).path == "/", "8192-byte header");
    check(receive(padded_header(8193)).method.empty(), "oversized header");
}

void test_responses()
{
    SocketPair pair;
    const http::Connection client(pair.fd[1], stopping);
    const std::string body("a\0b", 3);
    check(client.send_response("200 OK", "application/octet-stream", body), "send response");
    const auto expected = "HTTP/1.1 200 OK\r\nConnection: close\r\nCache-Control: no-store\r\n"
                          "Content-Type: application/octet-stream\r\nContent-Length: 3\r\n\r\n" +
                          body;
    check(pair.response() == expected, "binary response and Content-Length");

    SocketPair broken;
    check(shutdown(broken.fd[0], SHUT_RDWR) == 0, "disconnect");
    check(!http::Connection(broken.fd[1], stopping).send_bytes("x", 1), "closed peer");
}

std::string file_response(int fd, const std::string &method, const std::string &range)
{
    SocketPair pair;
    http::Request request{method, "/recordings/1.mp4", range};
    const http::Connection client(pair.fd[1], stopping);
    check(client.send_file(fd, request, "video/mp4"), "send file");
    return pair.response();
}

void test_files()
{
    auto *file = std::tmpfile();
    check(file != nullptr, "tmpfile");
    check(std::fwrite("0123456789", 1, 10, file) == 10 && std::fflush(file) == 0, "write file");
    const int fd = fileno(file);
    const auto full = file_response(fd, "GET", "");
    check(full.find("HTTP/1.1 200 OK") == 0 && full.find("\r\n\r\n0123456789") != std::string::npos,
          "whole file");
    const auto part = file_response(fd, "GET", "bytes=2-4");
    check(part.find("HTTP/1.1 206 Partial Content") == 0 &&
              part.find("Content-Length: 3\r\nContent-Range: bytes 2-4/10\r\n\r\n234") !=
                  std::string::npos,
          "byte range");
    check(file_response(fd, "HEAD", "bytes=2-4") + "234" == part, "HEAD sends no file bytes");
    const auto tail = file_response(fd, "GET", "bytes=8-");
    check(tail.find("\r\n\r\n89") != std::string::npos &&
              file_response(fd, "GET", "bytes=-2") == tail,
          "open and suffix ranges");
    const auto invalid = file_response(fd, "GET", "bytes=10-");
    check(invalid.find("HTTP/1.1 416") == 0 &&
              invalid.find("Content-Range: bytes */10\r\n") != std::string::npos,
          "unsatisfiable range");
    check(file_response(-1, "GET", "").find("HTTP/1.1 404") == 0, "missing file");
    std::fclose(file);
}

} // namespace

int main()
{
    test_requests();
    test_responses();
    test_files();
    std::puts("HTTP request, response and file tests passed");
}
