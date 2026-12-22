/**
 * @file
 * @brief 网页服务与相机采集共用一个 Preview，向浏览器发送带检测框的 MJPEG。
 *
 * - 主线程 run_mjpeg_server 处理 HTTP 请求，收到预览请求时启动发送线程。
 * - 采集线程 capture_frames 取帧、检测、处理录像，按需调用 publish_preview。
 * - 发送线程 serve_stream 等待新的 JPEG，在锁外发送，慢连接可以跳过中间帧。
 */
#include "mjpeg_server.h"

#include "web_pages.h"

#include "camera.h"
#include "detection.h"
#include "network/http.h"
#include "network/tcp.h"
#include "unique_fd.h"
#include "turbojpeg.h"
#ifdef ENABLE_RECORDING
#include "event_recorder.h"
#endif

#include <netinet/in.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <csignal>
#include <cstdio>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <system_error>
#include <thread>
#include <utility>

namespace {

using Clock = std::chrono::steady_clock;

constexpr unsigned short kPort = 8080;
constexpr unsigned int kFramesPerReport = 100;

// 信号处理函数只设置无锁的退出标志，唤醒和回收线程交给主循环。
static_assert(ATOMIC_BOOL_LOCK_FREE == 2, "signal handler needs a lock-free atomic bool");
std::atomic<bool> stopping{false};

// 一帧 JPEG 与产生它的分段耗时一起交给发送线程，跳帧时统计仍与画面对应。
struct PreviewFrame {
    std::unique_ptr<unsigned char, decltype(&tjFree)> jpeg{nullptr, tjFree};
    unsigned long jpeg_size = 0;
    CameraFrameTiming camera;
    DetectionFrameTiming detector;
    Clock::duration encoding{};
};

// active 表示有预览连接。mutex 保护 latest 的读写，available 用来等待新帧。
// latest 只保留最近发布的 JPEG，避免网络变慢时积压旧画面。
struct Preview {
    std::atomic<bool> active{false};
    std::mutex mutex;
    std::condition_variable available;
    std::shared_ptr<const PreviewFrame> latest;
};

struct StreamTiming {
    unsigned int frames = 0;
    Clock::duration camera_wait{};
    Clock::duration conversion{};
    Clock::duration detection{};
    Clock::duration drawing{};
    Clock::duration encoding{};
    Clock::duration sending{};
};

void stop_server(int)
{
    stopping.store(true);
}

/**
 * @brief 将已经画框的 RGB 帧压缩成 JPEG，并替换共享的最新帧。
 * @param[in,out] preview 采集和发送线程共享的预览状态。
 * @param[in] encoder 采集线程复用的 TurboJPEG 压缩器。
 * @param[in] image 从相机借用的 RGB 图像，本次调用内完成压缩。
 * @param[in] camera_timing 当前帧的等待和转色耗时。
 * @param[in] detection_timing 当前帧的检测和画框耗时。
 */
void publish_preview(Preview &preview, void *encoder, const image_buffer_t &image,
                     const CameraFrameTiming &camera_timing,
                     const DetectionFrameTiming &detection_timing)
{
    unsigned char *jpeg = nullptr;
    unsigned long size = 0;
    const auto started = Clock::now();
    const auto result = tjCompress2(encoder, image.virt_addr, image.width, 0, image.height,
                                    TJPF_RGB, &jpeg, &size, TJSAMP_420, 80, TJFLAG_FASTDCT);
    std::unique_ptr<unsigned char, decltype(&tjFree)> pixels(jpeg, tjFree);
    if (result < 0) {
        std::fprintf(stderr, "JPEG encoding failed: %s\n", tjGetErrorStr());
        return;
    }

    auto frame = std::make_shared<PreviewFrame>();
    frame->encoding = Clock::now() - started;
    frame->camera = camera_timing;
    frame->detector = detection_timing;
    frame->jpeg = std::move(pixels);
    frame->jpeg_size = size;
    // 压缩完成后只在锁内替换指针。发送中的旧帧由发送线程继续持有。
    {
        std::lock_guard<std::mutex> lock(preview.mutex);
        preview.latest = std::move(frame);
    }
    preview.available.notify_one();
}

/**
 * @brief 在独立线程中复用同一次相机取帧和检测，为预览和录像供帧。
 * @param[in] device V4L2 设备路径。
 * @param[in,out] detector RKNN 检测器。
 * @param[in,out] preview 浏览器预览状态。
 * @param[in,out] recorder 可选录像器，启用后无需等待浏览器连接。
 * @param[in] encoder 浏览器预览使用的 JPEG 压缩器。
 */
void capture_frames(const char *device, Detector &detector, Preview &preview,
                    EventRecorder *recorder, void *encoder)
{
    // [&] 让这个局部函数按引用访问 recorder 和 preview，每次调用都重新判断。
    // 事件模式无人观看时仍须检测人物，普通预览模式只在有连接时采集。
    const auto needs_capture = [&] {
        return !stopping.load() && (recorder || preview.active);
    };

    unsigned int restarts = 0;
    unsigned int healthy_frames = 0;
    while (!stopping.load()) {
        if (!needs_capture()) {
            restarts = 0;
            healthy_frames = 0;
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            continue;
        }

        // 一次开流对应一个 Camera。离开此作用域会停流并归还资源，再决定是否重开。
        {
            Camera camera;
            if (camera.open(device)) {
                image_buffer_t image{};
                CameraFrameTiming frame_timing{};
                DetectionFrameTiming detection_timing{};
                while (needs_capture() && camera.read(image, &frame_timing)) {
                    // 检测返回值表示调用是否成功，person 单独报告本帧是否有人。
                    bool person = false;
                    if (!detector.detect_and_draw(image, false, &detection_timing,
                                                  recorder ? &person : nullptr)) {
                        break;
                    }
#ifdef ENABLE_RECORDING
                    // 录像器接收画框后的 RGB 图像，按事件或手动请求决定是否写入。
                    if (recorder) {
                        recorder->process_frame(image, person);
                    }
#endif
                    // JPEG 仅用于浏览器预览。无人观看时跳过压缩，录像仍可继续。
                    if (preview.active) {
                        publish_preview(preview, encoder, image, frame_timing, detection_timing);
                    }
                    // 连续处理一段正常帧后清零重试计数，避免零星故障累计触发长暂停。
                    if (++healthy_frames == kFramesPerReport) {
                        restarts = 0;
                        healthy_frames = 0;
                    }
                }
            }
        }

#ifdef ENABLE_RECORDING
        if (recorder) {
            recorder->finish();
        }
#endif
        // 预览客户端主动断开且未启用录像时，回到空闲等待，不计为采集故障。
        if (needs_capture()) {
            healthy_frames = 0;
            ++restarts;
            if (restarts >= 3) {
                std::fprintf(stderr, "[camera] capture stalled, retrying after a pause\n");
                std::this_thread::sleep_for(std::chrono::seconds(2));
                restarts = 0;
            } else {
                std::fprintf(stderr, "[camera] capture interrupted, reopening (%u/3)\n", restarts);
                std::this_thread::sleep_for(std::chrono::milliseconds(250));
            }
        }
    }
}

double average_ms(Clock::duration elapsed, unsigned int frames)
{
    return std::chrono::duration<double, std::milli>(elapsed).count() / frames;
}

// [perf] 只统计成功发送的预览帧。跳帧或无人预览时，不能据此推断传感器帧率。
void report_frame(const PreviewFrame &frame, Clock::time_point sent_at, Clock::duration sending,
                  StreamTiming &total, Clock::time_point &window_started)
{
    ++total.frames;
    total.camera_wait += frame.camera.wait;
    total.conversion += frame.camera.conversion;
    total.detection += frame.detector.detection;
    total.drawing += frame.detector.drawing;
    total.encoding += frame.encoding;
    total.sending += sending;
    if (total.frames == kFramesPerReport) {
        const double seconds = std::chrono::duration<double>(sent_at - window_started).count();
        std::printf(
            "[perf] %u frames | %.1f FPS | avg ms: camera_wait %.2f, nv12_to_rgb %.2f, "
            "detect %.2f, draw %.2f, jpeg %.2f, send %.2f\n",
            total.frames, total.frames / seconds, average_ms(total.camera_wait, total.frames),
            average_ms(total.conversion, total.frames), average_ms(total.detection, total.frames),
            average_ms(total.drawing, total.frames), average_ms(total.encoding, total.frames),
            average_ms(total.sending, total.frames));
        std::fflush(stdout);
        total = StreamTiming{};
        window_started = sent_at;
    }
}

/**
 * @brief 在同一个 HTTP 响应中逐帧发送 JPEG，连接断开、等待超时或服务停止时退出。
 * @param[in] fd 发送线程持有的客户端套接字。
 * @param[in,out] preview 共享预览状态，采集线程通过 available 通知新帧。
 */
void serve_stream(int fd, Preview &preview)
{
    const http::Connection client(fd, stopping);
    constexpr char kHeader[] = "HTTP/1.1 200 OK\r\nConnection: close\r\nCache-Control: no-store\r\n"
                               "Content-Type: multipart/x-mixed-replace; boundary=frame\r\n\r\n";
    std::shared_ptr<const PreviewFrame> frame;
    StreamTiming total{};
    auto window_started = Clock::now();
    bool sent_header = false;
    while (!stopping.load()) {
        {
            std::unique_lock<std::mutex> lock(preview.mutex);
            // 没有新帧时释放锁并等待。醒来后重新持锁检查，避免重复发送同一帧。
            if (!preview.available.wait_for(lock, std::chrono::seconds(12), [&] {
                    return stopping.load() || (preview.latest && frame != preview.latest);
                })) {
                break;
            }
            if (stopping.load()) {
                return;
            }
            // 只复制 shared_ptr。即使 latest 被替换，下面发送用的 JPEG 也仍然有效。
            frame = preview.latest;
        }
        // 网络发送可能阻塞，必须在释放预览锁后进行。
        if (!sent_header) {
            if (!client.send_bytes(kHeader, sizeof(kHeader) - 1)) {
                return;
            }
            sent_header = true;
        }

        char part[128];
        const auto length = std::snprintf(part, sizeof(part),
                                          "--frame\r\nContent-Type: image/jpeg\r\n"
                                          "Content-Length: %lu\r\n\r\n",
                                          frame->jpeg_size);
        const auto started = Clock::now();
        if (!client.send_bytes(part, length) ||
            !client.send_bytes(frame->jpeg.get(), frame->jpeg_size) ||
            !client.send_bytes("\r\n", 2)) {
            return;
        }
        const auto sent_at = Clock::now();
        report_frame(*frame, sent_at, sent_at - started, total, window_started);
    }
    if (!sent_header) {
        client.send_response("503 Service Unavailable");
    }
}

/**
 * @brief 将预览连接移交给发送线程。调用前已确认没有其他活跃预览。
 * @param[in] socket 独占本次预览的已连接套接字。
 * @param[in,out] preview 采集和发送线程共享的最新帧。
 * @param[in,out] viewer 回收上一次预览线程后再启动新线程。
 */
void start_viewer(UniqueFd socket, Preview &preview, std::thread &viewer)
{
    if (viewer.joinable()) {
        viewer.join();
    }
    {
        std::lock_guard<std::mutex> lock(preview.mutex);
        // 新连接从下一张图开始，避免先显示上次预览遗留的画面。
        preview.latest.reset();
    }

    preview.active.store(true);
    try {
        // C++11 的 std::thread 按值接收移动参数，线程退出时自动关闭连接。
        viewer = std::thread(
            [&preview](UniqueFd connection) {
                serve_stream(connection.get(), preview);
                preview.active.store(false);
            },
            std::move(socket));
    } catch (const std::system_error &error) {
        // 线程未启动时由局部对象或线程参数释放连接，允许浏览器重新连接。
        preview.active.store(false);
        std::fprintf(stderr, "Cannot start preview thread: %s\n", error.what());
    }
}

#ifdef ENABLE_RECORDING
// 只列出录像器已经完成封装并发布的文件，供网页刷新列表。
void serve_recordings(const http::Connection &client, const EventRecorder &recorder)
{
    std::string body = "[";
    for (const auto &name : recorder.recordings()) {
        if (body.size() > 1) {
            body += ',';
        }
        body += '"' + name + '"';
    }
    body += ']';
    client.send_response("200 OK", "application/json", body);
}
#endif

/**
 * @brief 根据请求方法和路径选择相机业务。HTTP 模块负责接收、解析和发送。
 * @param[in] socket 接管本次连接，普通请求在函数退出时自动关闭。
 * @param[in,out] preview 采集线程与预览线程共用的最新帧。
 * @param[in,out] viewer 当前预览的发送线程。
 * @param[in,out] recorder 普通预览模式下为空。
 */
void handle_client(UniqueFd socket, Preview &preview, std::thread &viewer, EventRecorder *recorder)
{
    const http::Connection client(socket.get(), stopping);
    const auto request = client.read_request();

    if (request.method == "GET" && request.path == "/stream.mjpg") {
        if (preview.active) {
            client.send_response("503 Service Unavailable");
        } else {
            // 转交后主线程不再读写或关闭这条连接。
            start_viewer(std::move(socket), preview, viewer);
        }
        return;
    }

    if (request.method == "GET" && request.path == "/") {
        const char *page = kPage;
#ifdef ENABLE_RECORDING
        if (recorder) {
            page = kEventsPage;
        }
#endif
        client.send_response("200 OK", "text/html; charset=utf-8", page);
        return;
    }

#ifdef ENABLE_RECORDING
    if (recorder && request.method == "POST" && request.path == "/record") {
        // 202 表示请求已接收，采集线程在处理后续图像时才会开始录制。
        client.send_response(recorder->request_manual() ? "202 Accepted" : "409 Conflict");
        return;
    }
    if (recorder && request.method == "GET" && request.path == "/recordings") {
        serve_recordings(client, *recorder);
        return;
    }

    constexpr char kPrefix[] = "/recordings/";
    const auto prefix_size = sizeof(kPrefix) - 1;
    if (recorder && (request.method == "GET" || request.method == "HEAD") &&
        request.path.compare(0, prefix_size, kPrefix) == 0) {
        const UniqueFd file(recorder->open_recording(request.path.substr(prefix_size)));
        client.send_file(file.get(), request, "video/mp4");
        return;
    }
#else
    (void)recorder;
#endif
    client.send_response("404 Not Found");
}

} // namespace

// 服务入口。先准备可选录像器、监听套接字和压缩器，再启动采集和 HTTP 请求循环。
bool run_mjpeg_server(const char *device, Detector &detector, const char *recordings_directory)
{
    EventRecorder *recorder = nullptr;
#ifdef ENABLE_RECORDING
    EventRecorder event_recorder;
    if (recordings_directory) {
        if (!event_recorder.open(recordings_directory)) {
            return false;
        }
        recorder = &event_recorder;
    }
#else
    (void)recordings_directory;
#endif
    const auto listener = net::listen_tcp(INADDR_ANY, kPort);
    if (!listener) {
        return false;
    }

    std::unique_ptr<void, decltype(&tjDestroy)> encoder(tjInitCompress(), tjDestroy);
    if (!encoder) {
        std::fprintf(stderr, "Cannot initialize the JPEG encoder\n");
        return false;
    }

    stopping.store(false);
    struct sigaction action {};
    action.sa_handler = stop_server;
    sigemptyset(&action.sa_mask);
    sigaction(SIGINT, &action, nullptr);
    sigaction(SIGTERM, &action, nullptr);

    // std::ref 让采集线程使用同一个检测器和预览状态。退出前必须先等待线程结束。
    Preview preview;
    std::thread capture(capture_frames, device, std::ref(detector), std::ref(preview), recorder,
                        encoder.get());
    std::thread viewer;
    std::printf("Open http://<board-ip>:%hu/ in your browser. Press Ctrl+C to stop.\n", kPort);
    std::fflush(stdout);
    bool success = true;

    while (!stopping.load()) {
        auto client = net::accept_client(listener, stopping);
        if (!client) {
            success = stopping.load();
            break;
        }
        handle_client(std::move(client), preview, viewer, recorder);
    }

    // 唤醒可能正在等新帧的发送线程。所有线程退出后才销毁预览状态和压缩器。
    stopping.store(true);
    preview.available.notify_all();
    capture.join();
    if (viewer.joinable()) {
        viewer.join();
    }
    return success;
}
