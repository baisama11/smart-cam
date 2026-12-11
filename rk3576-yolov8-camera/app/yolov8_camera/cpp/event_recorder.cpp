#include "event_recorder.h"

#include <gst/app/gstappsrc.h>

#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <functional>

namespace {

constexpr int kFrameRate = 15;
constexpr unsigned int kPersonFrames = 3;
constexpr auto kManualDuration = std::chrono::seconds(10);
constexpr auto kPersonTail = std::chrono::seconds(3);
constexpr auto kClipLimit = std::chrono::seconds(60);
constexpr guint64 kQueueLimit = 12;
constexpr char kPipeline[] =
    "appsrc name=frames format=time is-live=true block=false "
    "! videoconvert ! video/x-raw,format=I420 "
    "! x264enc speed-preset=ultrafast tune=zerolatency bitrate=2000 key-int-max=30 "
    "! h264parse ! mp4mux faststart=true ! filesink name=output sync=false";

bool recording_name(const std::string &name)
{
    if (name.size() < 5 || name.compare(name.size() - 4, 4, ".mp4") != 0 || name.front() < '0' ||
        name.front() > '9') {
        return false;
    }
    return name.find_first_not_of("0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz-",
                                  0) == name.size() - 4;
}

void print_gst_error(GstMessage *message)
{
    GError *error = nullptr;
    gst_message_parse_error(message, &error, nullptr);
    std::fprintf(stderr, "[recording] %s\n", error ? error->message : "GStreamer error");
    g_clear_error(&error);
}

} // namespace

EventRecorder::~EventRecorder()
{
    finish();
    if (directory_fd_ >= 0) {
        close(directory_fd_);
    }
}

/**
 * @brief 初始化录像管线所需插件，并打开用于保存和回放录像的目录。
 * @param[in] directory 录像保存目录。
 * @return 目录和管线准备成功时返回 true。
 */
bool EventRecorder::open(const char *directory)
{
    GError *error = nullptr;
    if (!gst_init_check(nullptr, nullptr, &error)) {
        std::fprintf(stderr, "[recording] %s\n", error ? error->message : "GStreamer init failed");
        g_clear_error(&error);
        return false;
    }
    auto *check = gst_parse_launch(kPipeline, &error);
    if (check) {
        gst_object_unref(check);
    }
    if (error || !check) {
        std::fprintf(stderr, "[recording] %s\n", error ? error->message : "cannot create pipeline");
        g_clear_error(&error);
        return false;
    }

    if (mkdir(directory, 0750) < 0 && errno != EEXIST) {
        std::perror("Cannot create recording directory");
        return false;
    }
    directory_fd_ = ::open(directory, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (directory_fd_ < 0) {
        std::perror("Cannot open recording directory");
        return false;
    }
    directory_ = directory;
    return true;
}

// HTTP 线程只投递手动录制请求，实际录制由采集线程启动。
bool EventRecorder::request_manual()
{
    State idle = State::Idle;
    return state_.compare_exchange_strong(idle, State::Requested);
}

/**
 * @brief 按检测结果处理当前帧，用同一次采集和画框的结果生成录像。
 * @param[in] image 已绘制检测结果的 RGB 图像。
 * @param[in] person 当前帧是否检测到人。
 */
void EventRecorder::process_frame(const image_buffer_t &image, bool person)
{
    const auto now = Clock::now();
    consecutive_person_ = person ? std::min(consecutive_person_ + 1, kPersonFrames) : 0;
    if (person) {
        last_person_ = now;
    }

    State mode = state_.load();
    if (mode == State::Idle && consecutive_person_ == kPersonFrames && now >= retry_after_) {
        State idle = State::Idle;
        if (state_.compare_exchange_strong(idle, State::Person)) {
            mode = State::Person;
        } else {
            mode = idle;
        }
    }
    if (mode == State::Idle) {
        return;
    }
    if (mode == State::Requested) {
        mode = State::Manual;
        state_.store(mode);
    }
    if (!pipeline_ && !start(image, now, mode)) {
        close_clip(false);
        return;
    }

    const auto elapsed = now - started_;
    if ((mode == State::Manual && elapsed >= kManualDuration) ||
        (mode == State::Person && (now - last_person_ >= kPersonTail || elapsed >= kClipLimit))) {
        finish();
        return;
    }
    if (!push_frame(image, now)) {
        close_clip(false);
    }
}

// 先写临时文件，收到 EOS 后才发布可回放的 MP4。
bool EventRecorder::start(const image_buffer_t &image, Clock::time_point now, State mode)
{
    if (!gst_video_info_set_format(&video_info_, GST_VIDEO_FORMAT_RGB, image.width, image.height)) {
        return false;
    }
    video_info_.fps_n = kFrameRate;
    video_info_.fps_d = 1;

    const std::time_t current = std::time(nullptr);
    std::tm utc{};
    char timestamp[32]{};
    if (!gmtime_r(&current, &utc) ||
        !std::strftime(timestamp, sizeof(timestamp), "%Y%m%d-%H%M%S", &utc)) {
        return false;
    }
    const std::string pattern = directory_ + "/" + timestamp +
                                (mode == State::Manual ? "-manual-" : "-person-") +
                                "XXXXXX.mp4.part";
    std::vector<char> path(pattern.begin(), pattern.end());
    path.push_back('\0');
    const int file = mkostemps(path.data(), 9, O_CLOEXEC);
    if (file < 0) {
        std::perror("Cannot create recording file");
        return false;
    }
    close(file);
    temporary_path_ = path.data();

    GError *error = nullptr;
    pipeline_ = gst_parse_launch(kPipeline, &error);
    if (error || !pipeline_) {
        std::fprintf(stderr, "[recording] %s\n", error ? error->message : "cannot start pipeline");
        g_clear_error(&error);
        return false;
    }
    source_ = gst_bin_get_by_name(GST_BIN(pipeline_), "frames");
    auto *sink = gst_bin_get_by_name(GST_BIN(pipeline_), "output");
    g_object_set(sink, "location", temporary_path_.c_str(), nullptr);
    gst_object_unref(sink);

    auto *caps = gst_video_info_to_caps(&video_info_);
    gst_app_src_set_caps(GST_APP_SRC(source_), caps);
    gst_caps_unref(caps);
    bus_ = gst_element_get_bus(pipeline_);
    if (gst_element_set_state(pipeline_, GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE) {
        return false;
    }
    started_ = now;
    last_pts_ = GST_CLOCK_TIME_NONE;
    std::printf("[recording] started %s\n", mode == State::Manual ? "manual" : "person event");
    std::fflush(stdout);
    return true;
}

// 复制相机将复用的像素，给 GStreamer 独立的缓冲区和单调时钟时间戳。
bool EventRecorder::push_frame(const image_buffer_t &image, Clock::time_point now)
{
    if (auto *message = gst_bus_pop_filtered(bus_, GST_MESSAGE_ERROR)) {
        print_gst_error(message);
        gst_message_unref(message);
        return false;
    }
    if (image.width != video_info_.width || image.height != video_info_.height ||
        image.format != IMAGE_FORMAT_RGB888) {
        std::fprintf(stderr, "[recording] camera frame format changed\n");
        return false;
    }
    if (gst_app_src_get_current_level_buffers(GST_APP_SRC(source_)) >= kQueueLimit) {
        std::fprintf(stderr, "[recording] encoder queue is full\n");
        return false;
    }
    auto *buffer = gst_buffer_new_allocate(nullptr, video_info_.size, nullptr);
    GstMapInfo map{};
    if (!buffer || !gst_buffer_map(buffer, &map, GST_MAP_WRITE)) {
        if (buffer) {
            gst_buffer_unref(buffer);
        }
        return false;
    }

    const auto row_bytes = static_cast<std::size_t>(image.width) * 3;
    const auto stride = static_cast<std::size_t>(video_info_.stride[0]);
    for (int row = 0; row < image.height; ++row) {
        std::memcpy(map.data + row * stride, image.virt_addr + row * row_bytes, row_bytes);
        std::memset(map.data + row * stride + row_bytes, 0, stride - row_bytes);
    }
    gst_buffer_unmap(buffer, &map);
    const auto pts = std::chrono::duration_cast<std::chrono::nanoseconds>(now - started_).count();
    GST_BUFFER_PTS(buffer) = static_cast<GstClockTime>(pts);
    GST_BUFFER_DURATION(buffer) = last_pts_ == GST_CLOCK_TIME_NONE
                                      ? GST_SECOND / kFrameRate
                                      : GST_BUFFER_PTS(buffer) - last_pts_;
    last_pts_ = GST_BUFFER_PTS(buffer);
    return gst_app_src_push_buffer(GST_APP_SRC(source_), buffer) == GST_FLOW_OK;
}

/** @brief 结束当前录像并等待 MP4 写完，供录满、相机中断及正常退出时调用。 */
void EventRecorder::finish()
{
    consecutive_person_ = 0;
    if (!pipeline_) {
        return;
    }
    bool completed = false;
    if (last_pts_ != GST_CLOCK_TIME_NONE &&
        gst_app_src_end_of_stream(GST_APP_SRC(source_)) == GST_FLOW_OK) {
        auto *message = gst_bus_timed_pop_filtered(
            bus_, 4 * GST_SECOND, static_cast<GstMessageType>(GST_MESSAGE_EOS | GST_MESSAGE_ERROR));
        if (message) {
            completed = GST_MESSAGE_TYPE(message) == GST_MESSAGE_EOS;
            if (!completed) {
                print_gst_error(message);
            }
            gst_message_unref(message);
        }
    }
    close_clip(completed);
}

void EventRecorder::close_clip(bool completed)
{
    if (pipeline_) {
        gst_element_set_state(pipeline_, GST_STATE_NULL);
        if (bus_) {
            gst_object_unref(bus_);
        }
        if (source_) {
            gst_object_unref(source_);
        }
        gst_object_unref(pipeline_);
        pipeline_ = nullptr;
        source_ = nullptr;
        bus_ = nullptr;
    }
    if (!temporary_path_.empty()) {
        if (completed) {
            const std::string final_path = temporary_path_.substr(0, temporary_path_.size() - 5);
            if (link(temporary_path_.c_str(), final_path.c_str()) == 0) {
                std::printf("[recording] saved %s\n", final_path.c_str());
                std::fflush(stdout);
            } else {
                std::perror("Cannot publish recording");
                completed = false;
            }
        }
        unlink(temporary_path_.c_str());
        temporary_path_.clear();
    }
    if (!completed) {
        retry_after_ = Clock::now() + std::chrono::seconds(5);
        std::fprintf(stderr, "[recording] clip could not be saved\n");
    }
    state_.store(State::Idle);
}

// 只枚举已经完成封装的录像，按文件名中的 UTC 时间倒序排列。
std::vector<std::string> EventRecorder::recordings() const
{
    std::vector<std::string> names;
    const int descriptor = openat(directory_fd_, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (descriptor < 0) {
        return names;
    }
    DIR *dir = fdopendir(descriptor);
    if (!dir) {
        close(descriptor);
        return names;
    }
    while (const auto *entry = readdir(dir)) {
        if (recording_name(entry->d_name)) {
            struct stat info {};
            if (fstatat(descriptor, entry->d_name, &info, AT_SYMLINK_NOFOLLOW) == 0 &&
                S_ISREG(info.st_mode)) {
                names.emplace_back(entry->d_name);
            }
        }
    }
    closedir(dir);
    std::sort(names.begin(), names.end(), std::greater<std::string>{});
    return names;
}

int EventRecorder::open_recording(const std::string &name) const
{
    if (!recording_name(name)) {
        return -1;
    }
    return openat(directory_fd_, name.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
}
