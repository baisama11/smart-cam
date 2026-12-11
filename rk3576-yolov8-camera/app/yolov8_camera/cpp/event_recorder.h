#pragma once

#include "common.h"

#include <gst/gst.h>
#include <gst/video/video.h>

#include <atomic>
#include <chrono>
#include <string>
#include <vector>

class EventRecorder {
public:
    ~EventRecorder();
    bool open(const char *directory);
    bool request_manual();
    void process_frame(const image_buffer_t &image, bool person);
    void finish();
    std::vector<std::string> recordings() const;
    int open_recording(const std::string &name) const;

private:
    using Clock = std::chrono::steady_clock;
    enum class State { Idle, Requested, Manual, Person };

    bool start(const image_buffer_t &image, Clock::time_point now, State mode);
    bool push_frame(const image_buffer_t &image, Clock::time_point now);
    void close_clip(bool completed);

    std::atomic<State> state_{State::Idle};
    std::string directory_;
    int directory_fd_ = -1;
    GstElement *pipeline_ = nullptr;
    GstElement *source_ = nullptr;
    GstBus *bus_ = nullptr;
    GstVideoInfo video_info_{};
    std::string temporary_path_;
    Clock::time_point started_{};
    Clock::time_point last_person_{};
    Clock::time_point retry_after_{};
    unsigned int consecutive_person_ = 0;
    GstClockTime last_pts_ = GST_CLOCK_TIME_NONE;
};
