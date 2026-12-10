#include "mjpeg_server.h"

#include "camera.h"
#include "detection.h"
#include "turbojpeg.h"

#include <arpa/inet.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <limits>
#include <memory>
#include <string>

namespace {

using Clock = std::chrono::steady_clock;

constexpr unsigned short kPort = 8080;
constexpr unsigned int kFramesPerReport = 100;
constexpr unsigned int kMaxCameraRestarts = 3;
constexpr char kPage[] =
    "<!doctype html><html lang=en><meta charset=utf-8>"
    "<meta name=viewport content='width=device-width,initial-scale=1'>"
    "<link rel=icon href='data:,'><title>YOLOv8 Camera</title>"
    "<body><img src='/stream.mjpg' alt='Camera preview' style='max-width:100%;height:auto'></body></html>";

volatile std::sig_atomic_t stopping = 0;

struct Socket {
    explicit Socket(int value) : fd(value)
    {
    }
    ~Socket()
    {
        if (fd >= 0)
            close(fd);
    }
    Socket(const Socket &) = delete;
    Socket &operator=(const Socket &) = delete;
    const int fd;
};

// 收到退出信号时只设置标志，等待服务循环退出。
void stop_server(int)
{
    stopping = 1;
}

// 发送完整的数据段，处理 TCP 单次 send 只写出一部分的情况。
bool send_bytes(int fd, const void *data, std::size_t size)
{
    const auto *bytes = static_cast<const char *>(data);
    while (size > 0 && !stopping) {
        const auto sent = send(fd, bytes, size, MSG_NOSIGNAL);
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

// 发送 HTTP 响应文本，用于状态行、响应头和页面内容。
bool send_text(int fd, const char *message)
{
    return send_bytes(fd, message, std::strlen(message));
}

// 读取 GET 请求头并提取路径。请求不完整或格式不符时返回空字符串。
std::string get_request_path(int fd)
{
    std::string request;
    char chunk[1024];
    while (!stopping && request.size() < 8192) {
        const auto received = recv(fd, chunk, sizeof(chunk), 0);
        if (received <= 0) {
            break;
        }
        request.append(chunk, static_cast<std::size_t>(received));
        if (request.find("\r\n\r\n") != std::string::npos) {
            const auto end = request.find(' ', 4);
            if (request.compare(0, 4, "GET ") == 0 && end != std::string::npos &&
                request.compare(end + 1, 5, "HTTP/") == 0) {
                return request.substr(4, end - 4);
            }
            break;
        }
    }
    return {};
}

struct StreamTiming {
    unsigned int frames = 0;
    Clock::duration camera_wait{};
    Clock::duration conversion{};
    Clock::duration detection{};
    Clock::duration encoding{};
    Clock::duration sending{};
};

double average_ms(Clock::duration elapsed, unsigned int frames)
{
    return std::chrono::duration<double, std::milli>(elapsed).count() / frames;
}

// 为当前浏览器连接打开相机，并复用同一个 JPEG 编码器和输出缓冲区。
// 依次取帧、检测画框、编码，再把每张 JPEG 作为一个 HTTP 分段发送。
void serve_stream(int client, const char *device, Detector &detector)
{
    Camera camera;
    image_buffer_t image{};
    CameraFrameTiming frame_timing{};
    StreamTiming total{};
    unsigned int restarts = 0;
    unsigned int healthy_frames = 0;

    // 只对等待相机超时进行重开。连续输出正常后再恢复重试预算。
    const auto read_frame = [&] {
        while (!stopping) {
            if (camera.read(image, &frame_timing)) {
                return true;
            }
            if (stopping || !camera.timed_out()) {
                return false;
            }
            if (restarts == kMaxCameraRestarts) {
                std::fprintf(stderr, "[camera] capture still stalled after %u restarts\n",
                             restarts);
                return false;
            }
            healthy_frames = 0;
            std::fprintf(stderr, "[camera] capture timed out, reopening stream (%u/%u)\n",
                         ++restarts, kMaxCameraRestarts);
            if (!camera.open(device)) {
                return false;
            }
        }
        return false;
    };

    const bool opened = camera.open(device);
    auto window_started = Clock::now();
    if (!opened || !read_frame()) {
        send_text(
            client,
            "HTTP/1.1 503 Service Unavailable\r\nConnection: close\r\nContent-Length: 0\r\n\r\n");
        return;
    }

    std::unique_ptr<void, decltype(&tjDestroy)> encoder(tjInitCompress(), tjDestroy);
    const int width = image.width;
    const int height = image.height;
    const auto capacity = tjBufSize(width, height, TJSAMP_420);
    if (!encoder || capacity > static_cast<unsigned long>(std::numeric_limits<int>::max())) {
        std::fprintf(stderr, "Cannot initialize the JPEG encoder\n");
        send_text(
            client,
            "HTTP/1.1 500 Internal Server Error\r\nConnection: close\r\nContent-Length: 0\r\n\r\n");
        return;
    }
    std::unique_ptr<unsigned char, decltype(&tjFree)> jpeg(tjAlloc(static_cast<int>(capacity)),
                                                           tjFree);
    if (!jpeg) {
        std::fprintf(stderr, "Cannot allocate the JPEG output buffer\n");
        send_text(
            client,
            "HTTP/1.1 500 Internal Server Error\r\nConnection: close\r\nContent-Length: 0\r\n\r\n");
        return;
    }

    if (!send_text(client, "HTTP/1.1 200 OK\r\nConnection: close\r\nCache-Control: no-store\r\n"
                           "Content-Type: multipart/x-mixed-replace; boundary=frame\r\n\r\n")) {
        return;
    }
    do {
        if (image.width != width || image.height != height) {
            std::fprintf(stderr,
                         "[camera] resolution changed after reopening; reconnect to preview\n");
            return;
        }
        const auto detection_started = Clock::now();
        if (stopping || !detector.detect_and_draw(image, false)) {
            return;
        }
        const auto encoding_started = Clock::now();
        unsigned char *output = jpeg.get();
        unsigned long size = capacity;
        if (tjCompress2(encoder.get(), image.virt_addr, image.width, 0, image.height, TJPF_RGB,
                        &output, &size, TJSAMP_420, 80, TJFLAG_NOREALLOC | TJFLAG_FASTDCT) < 0) {
            std::fprintf(stderr, "JPEG encoding failed: %s\n", tjGetErrorStr());
            return;
        }

        const auto encoding_finished = Clock::now();
        char header[128];
        std::snprintf(header, sizeof(header),
                      "--frame\r\nContent-Type: image/jpeg\r\nContent-Length: %lu\r\n\r\n", size);
        const auto sending_started = Clock::now();
        if (!send_text(client, header) || !send_bytes(client, output, size) ||
            !send_text(client, "\r\n")) {
            return;
        }

        // 只累计成功发送的帧。FPS 按整段时间算，包含阶段之间的开销。
        const auto sent_at = Clock::now();
        ++total.frames;
        if (++healthy_frames == kFramesPerReport) {
            restarts = 0;
            healthy_frames = 0;
        }
        total.camera_wait += frame_timing.wait;
        total.conversion += frame_timing.conversion;
        total.detection += encoding_started - detection_started;
        total.encoding += encoding_finished - encoding_started;
        total.sending += sent_at - sending_started;
        if (total.frames == kFramesPerReport) {
            const double seconds = std::chrono::duration<double>(sent_at - window_started).count();
            std::printf(
                "[perf] %u frames | %.1f FPS | avg ms: camera_wait %.2f, nv12_to_rgb %.2f, "
                "detect_draw %.2f, jpeg %.2f, send %.2f\n",
                total.frames, total.frames / seconds, average_ms(total.camera_wait, total.frames),
                average_ms(total.conversion, total.frames),
                average_ms(total.detection, total.frames), average_ms(total.encoding, total.frames),
                average_ms(total.sending, total.frames));
            std::fflush(stdout);
            total = StreamTiming{};
            window_started = sent_at;
        }
    } while (read_frame());
}

// 按请求路径返回预览页面、打开 MJPEG 流，或返回 404。
void serve_client(int client, const char *device, Detector &detector)
{
    const timeval timeout{2, 0};
    if (setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)) < 0 ||
        setsockopt(client, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout)) < 0) {
        std::perror("setsockopt client timeout");
        return;
    }
    const auto path = get_request_path(client);
    if (path == "/") {
        char header[160];
        std::snprintf(header, sizeof(header),
                      "HTTP/1.1 200 OK\r\nContent-Type: text/html; charset=utf-8\r\n"
                      "Connection: close\r\nContent-Length: %zu\r\n\r\n",
                      sizeof(kPage) - 1);
        if (send_text(client, header)) {
            send_text(client, kPage);
        }
    } else if (path == "/stream.mjpg") {
        serve_stream(client, device, detector);
    } else {
        send_text(client,
                  "HTTP/1.1 404 Not Found\r\nConnection: close\r\nContent-Length: 0\r\n\r\n");
    }
}

} // namespace

// 监听 8080 端口，逐个处理浏览器连接，收到退出信号后关闭。
bool run_mjpeg_server(const char *device, Detector &detector)
{
    const Socket listener(socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0));
    if (listener.fd < 0) {
        std::perror("socket");
        return false;
    }
    const int reuse = 1;
    if (setsockopt(listener.fd, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse)) < 0) {
        std::perror("setsockopt reuse address");
        return false;
    }
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_ANY);
    address.sin_port = htons(kPort);
    if (bind(listener.fd, reinterpret_cast<sockaddr *>(&address), sizeof(address)) < 0 ||
        listen(listener.fd, 4) < 0) {
        std::perror("Cannot listen on TCP port 8080");
        return false;
    }

    struct sigaction action{};
    action.sa_handler = stop_server;
    sigemptyset(&action.sa_mask);
    sigaction(SIGINT, &action, nullptr);
    sigaction(SIGTERM, &action, nullptr);
    std::printf("Open http://<board-ip>:%hu/ in your browser. Press Ctrl+C to stop.\n", kPort);
    std::fflush(stdout);
    while (!stopping) {
        const Socket client(accept4(listener.fd, nullptr, nullptr, SOCK_CLOEXEC));
        if (client.fd < 0) {
            if (errno == EINTR) {
                continue;
            }
            std::perror("accept");
            return false;
        }
        serve_client(client.fd, device, detector);
    }
    return true;
}
