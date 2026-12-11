#include "mjpeg_server.h"

#include "camera.h"
#include "detection.h"
#include "turbojpeg.h"
#ifdef ENABLE_RECORDING
#include "event_recorder.h"
#endif

#include <arpa/inet.h>
#include <fcntl.h>
#include <poll.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

namespace {

using Clock = std::chrono::steady_clock;

constexpr unsigned short kPort = 8080;
constexpr unsigned int kFramesPerReport = 100;
constexpr char kPage[] =
    "<!doctype html><html lang=en><meta charset=utf-8>"
    "<meta name=viewport content='width=device-width,initial-scale=1'>"
    "<link rel=icon href='data:,'><title>YOLOv8 Camera</title>"
    "<body><img src='/stream.mjpg' alt='Camera preview' style='max-width:100%;height:auto'></body></html>";
#ifdef ENABLE_RECORDING
constexpr char kEventsPage[] = R"html(
<!doctype html>
<html lang="zh-CN">
<meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<link rel="icon" href="data:,">
<title>AI 相机</title>
<style>
:root { color-scheme: dark; font-family: Inter, system-ui, sans-serif; background: #101315; color: #edf0ed }
body { max-width: 1120px; margin: 0 auto; padding: clamp(16px, 4vw, 40px) }
header, .actions { display: flex; flex-wrap: wrap; justify-content: space-between; align-items: center; gap: 12px }
h1 { margin: 0; font-size: 1.65rem }
h2 { margin: 0; font-size: 1.05rem }
main { display: grid; grid-template-columns: minmax(0, 1.8fr) minmax(0, 1fr); gap: 18px; margin-top: 20px }
section { min-width: 0; background: #191e20; border: 1px solid #333c3b; border-radius: 12px; padding: 16px }
img, video { display: block; width: 100%; aspect-ratio: 16/9; object-fit: contain; background: #0b0e10; border-radius: 7px; margin-top: 12px }
video[hidden] { display: none }
button, a { font: inherit; color: #a7f3d0 }
button { cursor: pointer; background: #222d2a; border: 1px solid #486158; padding: 7px 10px; border-radius: 6px }
button:disabled { opacity: .65; cursor: wait }
ol { max-height: 18rem; overflow: auto; padding-left: 1.5em; overflow-wrap: anywhere }
li { margin: .65rem 0 }
#status { min-height: 1.5em; color: #c1ceca; margin-bottom: 0 }
small { color: #aabbb4 }
@media (max-width: 760px) { main { grid-template-columns: 1fr } }
</style>
<header>
  <h1>AI 相机</h1>
  <button id="record" type="button">录制 10 秒</button>
</header>
<p id="status" role="status"></p>
<main>
  <section>
    <h2>实时预览</h2>
    <img id="preview" src="/stream.mjpg" alt="带检测框的实时画面">
  </section>
  <section>
    <div class="actions"><h2>录像</h2><button id="refresh" type="button">刷新</button></div>
    <small>按录制时间排序 · UTC</small>
    <p id="empty" hidden>暂无已完成的录像。</p>
    <video id="player" controls preload="metadata" playsinline hidden></video>
    <ol id="clips"></ol>
  </section>
</main>
<script>
const preview = document.getElementById('preview');
const player = document.getElementById('player');
const list = document.getElementById('clips');
const empty = document.getElementById('empty');
const status = document.getElementById('status');
const record = document.getElementById('record');
let shown = '';
let refreshing = false;

async function refresh() {
    if (refreshing) return;
    refreshing = true;
    try {
        const response = await fetch('/recordings');
        if (!response.ok) throw new Error();
        const names = await response.json();
        const signature = names.join('\n');
        if (signature !== shown) {
            shown = signature;
            list.replaceChildren(...names.map(name => {
                const item = document.createElement('li');
                const link = document.createElement('a');
                link.href = '/recordings/' + encodeURIComponent(name);
                link.textContent = name;
                link.onclick = event => {
                    if (event.ctrlKey || event.metaKey || event.shiftKey) return;
                    event.preventDefault();
                    player.src = link.href;
                    player.hidden = false;
                    player.play().catch(() => {});
                };
                item.append(link);
                return item;
            }));
        }
        empty.hidden = names.length !== 0;
    } catch {
        status.textContent = '读取录像列表失败，请刷新重试。';
    } finally {
        refreshing = false;
    }
}

preview.addEventListener('error', () => {
    setTimeout(() => { preview.src = '/stream.mjpg?' + Date.now(); }, 2500);
});
record.onclick = async () => {
    record.disabled = true;
    try {
        const response = await fetch('/record', {method: 'POST'});
        status.textContent = response.ok
            ? '已请求手动录像，保存后会出现在列表中。'
            : response.status === 409 ? '当前已有录像正在进行。' : '无法开始录像。';
    } catch {
        status.textContent = '录像请求失败，请检查连接。';
    } finally {
        record.disabled = false;
    }
};
document.getElementById('refresh').onclick = refresh;
refresh();
setInterval(refresh, 3000);
</script>
</html>
)html";
#endif

static_assert(ATOMIC_BOOL_LOCK_FREE == 2, "signal handler needs a lock-free atomic bool");
std::atomic<bool> stopping{false};

struct Descriptor {
    explicit Descriptor(int value) : fd(value)
    {
    }

    ~Descriptor()
    {
        if (fd >= 0) {
            close(fd);
        }
    }

    Descriptor(const Descriptor &) = delete;
    Descriptor &operator=(const Descriptor &) = delete;
    const int fd;
};

struct Request {
    std::string method;
    std::string path;
    std::string range;
};

struct PreviewFrame {
    std::unique_ptr<unsigned char, decltype(&tjFree)> jpeg{nullptr, tjFree};
    unsigned long jpeg_size = 0;
    CameraFrameTiming camera;
    DetectionFrameTiming detector;
    Clock::duration encoding{};
};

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

// 发送完整的数据段，处理 TCP 单次 send 只写出一部分的情况。
bool send_bytes(int fd, const void *data, std::size_t size)
{
    const auto *bytes = static_cast<const char *>(data);
    while (size > 0 && !stopping.load()) {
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

void send_response(int fd, const char *status, const char *type = "text/plain",
                   const std::string &body = {})
{
    const auto header =
        std::string("HTTP/1.1 ") + status +
        "\r\nConnection: close\r\nCache-Control: no-store\r\nContent-Type: " + type +
        "\r\nContent-Length: " + std::to_string(body.size()) + "\r\n\r\n";
    if (send_bytes(fd, header.data(), header.size())) {
        send_bytes(fd, body.data(), body.size());
    }
}

// 只读取请求头，解析方法、路径和录像回放需要的 Range。
Request read_request(int fd)
{
    const auto deadline = Clock::now() + std::chrono::seconds(3);
    std::string data;
    char chunk[1024];
    std::size_t header_end = std::string::npos;
    while (!stopping.load() && data.size() < 8192 && Clock::now() < deadline) {
        const auto received = recv(fd, chunk, sizeof(chunk), 0);
        if (received <= 0) {
            return {};
        }
        data.append(chunk, static_cast<std::size_t>(received));
        header_end = data.find("\r\n\r\n");
        if (header_end != std::string::npos) {
            break;
        }
    }
    if (header_end == std::string::npos || header_end > 8192) {
        return {};
    }
    const auto first_line = data.find("\r\n");
    const auto method_end = data.find(' ');
    const auto path_end = data.find(' ', method_end + 1);
    if (method_end == std::string::npos || path_end >= first_line ||
        data.compare(path_end + 1, 5, "HTTP/") != 0) {
        return {};
    }

    Request request;
    request.method = data.substr(0, method_end);
    request.path = data.substr(method_end + 1, path_end - method_end - 1);
    request.path = request.path.substr(0, request.path.find('?'));
    for (auto line = first_line + 2; line < header_end;) {
        const auto next = data.find("\r\n", line);
        if (next - line >= 6 && strncasecmp(data.c_str() + line, "Range:", 6) == 0) {
            const auto value = data.find_first_not_of(" \t", line + 6);
            if (value < next) {
                request.range = data.substr(value, next - value);
                request.range.erase(request.range.find_last_not_of(" \t") + 1);
            }
            break;
        }
        line = next + 2;
    }
    return request;
}

/** @brief 只为已连接的浏览器编码 JPEG，并把最新帧交给发送线程。 */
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
 */
void capture_frames(const char *device, Detector &detector, Preview &preview,
                    EventRecorder *recorder, void *encoder)
{
    const auto needs_capture = [&] { return !stopping.load() && (recorder || preview.active); };

    unsigned int restarts = 0;
    unsigned int healthy_frames = 0;
    while (!stopping.load()) {
        if (!needs_capture()) {
            restarts = 0;
            healthy_frames = 0;
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            continue;
        }

        {
            Camera camera;
            if (camera.open(device)) {
                image_buffer_t image{};
                CameraFrameTiming frame_timing{};
                DetectionFrameTiming detection_timing{};
                while (needs_capture() && camera.read(image, &frame_timing)) {
                    bool person = false;
                    if (!detector.detect_and_draw(image, false, &detection_timing,
                                                  recorder ? &person : nullptr)) {
                        break;
                    }
#ifdef ENABLE_RECORDING
                    if (recorder) {
                        recorder->process_frame(image, person);
                    }
#endif
                    if (preview.active) {
                        publish_preview(preview, encoder, image, frame_timing, detection_timing);
                    }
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

// 只累计成功发送的画面，维持原有的每 100 帧性能日志。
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

void serve_stream(int client, Preview &preview)
{
    constexpr char kHeader[] = "HTTP/1.1 200 OK\r\nConnection: close\r\nCache-Control: no-store\r\n"
                               "Content-Type: multipart/x-mixed-replace; boundary=frame\r\n\r\n";
    std::shared_ptr<const PreviewFrame> frame;
    StreamTiming total{};
    auto window_started = Clock::now();
    bool sent_header = false;
    while (!stopping.load()) {
        {
            std::unique_lock<std::mutex> lock(preview.mutex);
            if (!preview.available.wait_for(lock, std::chrono::seconds(12), [&] {
                    return stopping.load() || (preview.latest && frame != preview.latest);
                })) {
                break;
            }
            if (stopping.load()) {
                return;
            }
            frame = preview.latest;
        }
        if (!sent_header) {
            if (!send_bytes(client, kHeader, sizeof(kHeader) - 1)) {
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
        if (!send_bytes(client, part, length) ||
            !send_bytes(client, frame->jpeg.get(), frame->jpeg_size) ||
            !send_bytes(client, "\r\n", 2)) {
            return;
        }
        const auto sent_at = Clock::now();
        report_frame(*frame, sent_at, sent_at - started, total, window_started);
    }
    if (!sent_header) {
        send_response(client, "503 Service Unavailable");
    }
}

#ifdef ENABLE_RECORDING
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

void serve_recording(int client, const EventRecorder &recorder, const Request &request)
{
    constexpr char kPrefix[] = "/recordings/";
    const Descriptor file(recorder.open_recording(request.path.substr(sizeof(kPrefix) - 1)));
    struct stat info {};
    if (file.fd < 0 || fstat(file.fd, &info) < 0 || !S_ISREG(info.st_mode) || info.st_size <= 0) {
        send_response(client, "404 Not Found");
        return;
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
            send_bytes(client, header.data(), header.size());
            return;
        }
        content_range = "Content-Range: bytes " + std::to_string(first) + "-" +
                        std::to_string(last) + "/" + std::to_string(size) + "\r\n";
    }
    std::uint64_t remaining = last - first + 1;
    const auto status = content_range.empty() ? "200 OK" : "206 Partial Content";
    const auto header = std::string("HTTP/1.1 ") + status +
                        "\r\nConnection: close\r\nContent-Type: video/mp4\r\n"
                        "Accept-Ranges: bytes\r\nContent-Length: " +
                        std::to_string(remaining) + "\r\n" + content_range + "\r\n";
    if (!send_bytes(client, header.data(), header.size()) || request.method == "HEAD") {
        return;
    }

    char chunk[65536];
    for (auto offset = static_cast<off_t>(first); remaining > 0 && !stopping.load();) {
        const auto count =
            pread(file.fd, chunk, std::min<std::uint64_t>(remaining, sizeof(chunk)), offset);
        if (count < 0 && errno == EINTR) {
            continue;
        }
        if (count <= 0 || !send_bytes(client, chunk, count)) {
            return;
        }
        offset += count;
        remaining -= count;
    }
}

void serve_recordings(int client, const EventRecorder &recorder)
{
    std::string body = "[";
    for (const auto &name : recorder.recordings()) {
        if (body.size() > 1) {
            body += ',';
        }
        body += '"' + name + '"';
    }
    body += ']';
    send_response(client, "200 OK", "application/json", body);
}
#endif

} // namespace

/**
 * @brief 在 8080 端口提供预览，可选开启独立采集、人物录像和网页回放。
 * @param[in] device V4L2 设备路径。
 * @param[in,out] detector 已初始化的检测器。
 * @param[in] recordings_directory 录像目录，传 nullptr 时按需开启预览采集。
 * @return 服务正常结束时返回 true。
 */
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
    const Descriptor listener(socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0));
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

    Preview preview;
    std::thread capture(capture_frames, device, std::ref(detector), std::ref(preview), recorder,
                        encoder.get());
    std::thread viewer;
    std::printf("Open http://<board-ip>:%hu/ in your browser. Press Ctrl+C to stop.\n", kPort);
    std::fflush(stdout);
    bool success = true;

    while (!stopping.load()) {
        pollfd readable{listener.fd, POLLIN, 0};
        const auto ready = poll(&readable, 1, 200);
        if (ready == 0 || (ready < 0 && errno == EINTR)) {
            continue;
        }
        if (ready < 0) {
            std::perror("poll HTTP listener");
            success = false;
            break;
        }
        const Descriptor client(accept4(listener.fd, nullptr, nullptr, SOCK_CLOEXEC));
        if (client.fd < 0) {
            if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) {
                continue;
            }
            std::perror("accept");
            success = false;
            break;
        }
        const timeval timeout{2, 0};
        if (setsockopt(client.fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)) < 0 ||
            setsockopt(client.fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout)) < 0) {
            std::perror("setsockopt client timeout");
            continue;
        }
        const auto request = read_request(client.fd);
        if (request.method == "GET" && request.path == "/stream.mjpg") {
            if (preview.active) {
                send_response(client.fd, "503 Service Unavailable");
                continue;
            }
            if (viewer.joinable()) {
                viewer.join();
            }
            const int viewer_fd = fcntl(client.fd, F_DUPFD_CLOEXEC, 0);
            if (viewer_fd < 0) {
                send_response(client.fd, "503 Service Unavailable");
                continue;
            }
            {
                std::lock_guard<std::mutex> lock(preview.mutex);
                preview.latest.reset();
            }
            preview.active.store(true);
            viewer = std::thread([viewer_fd, &preview] {
                const Descriptor connection(viewer_fd);
                serve_stream(connection.fd, preview);
                preview.active.store(false);
            });
        } else if (request.method == "GET" && request.path == "/") {
            const char *page = kPage;
#ifdef ENABLE_RECORDING
            if (recorder) {
                page = kEventsPage;
            }
#endif
            send_response(client.fd, "200 OK", "text/html; charset=utf-8", page);
#ifdef ENABLE_RECORDING
        } else if (recorder && request.method == "POST" && request.path == "/record") {
            if (recorder->request_manual()) {
                send_response(client.fd, "202 Accepted");
            } else {
                send_response(client.fd, "409 Conflict");
            }
        } else if (recorder && request.method == "GET" && request.path == "/recordings") {
            serve_recordings(client.fd, *recorder);
        } else if (recorder && (request.method == "GET" || request.method == "HEAD") &&
                   request.path.compare(0, 12, "/recordings/") == 0) {
            serve_recording(client.fd, *recorder, request);
#endif
        } else {
            send_response(client.fd, "404 Not Found");
        }
    }
    stopping.store(true);
    preview.available.notify_all();
    capture.join();
    if (viewer.joinable()) {
        viewer.join();
    }
    return success;
}
