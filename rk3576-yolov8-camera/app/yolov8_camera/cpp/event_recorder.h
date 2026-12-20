#pragma once

#include "common.h"

#include <gst/gst.h>
#include <gst/video/video.h>

#include <atomic>
#include <chrono>
#include <string>
#include <vector>

/**
 * @brief 管理手动录像和人物事件录像，同一时刻最多录制一个片段。
 *
 * HTTP 线程提交手动请求、列举和打开已保存的文件。采集线程依据检测结果和
 * 请求状态启动管线、逐帧送入图像并结束录像。销毁对象前应先停止这些调用。
 */
class EventRecorder {
public:
    ~EventRecorder();

    /**
     * @brief 启动采集前检查 GStreamer 管线并打开录像目录。
     * @param[in] directory 保存和回放录像的目录路径，目录不存在时尝试创建。
     * @return 插件检查和目录初始化均成功时返回 true。
     */
    bool open(const char *directory);

    /**
     * @brief 空闲时提交一次手动录像请求，由采集线程在处理帧时启动录像。
     * @return true 表示请求已受理，文件将在录像成功结束后出现。
     */
    bool request_manual();

    /**
     * @brief 每帧判断是否开始、继续或结束录像。无人预览时也要调用。
     * @param[in] image 已画框的紧密排列 RGB888 图像，调用期间像素须保持有效。
     * @param[in] person 当前帧是否检测到人。
     */
    void process_frame(const image_buffer_t &image, bool person);

    /** @brief 结束当前片段并等待封装结果，在录满、采集中断或退出时调用。 */
    void finish();

    /**
     * @brief 枚举可供网页回放的 MP4 文件，跳过录制中的临时文件。
     * @return 按文件名中的 UTC 时间倒序排列的文件名列表。
     */
    std::vector<std::string> recordings() const;

    /**
     * @brief 在录像目录内只读打开指定片段。
     * @param[in] name 录像文件名，不含目录。
     * @return 成功返回由调用方负责关闭的文件描述符，失败返回 -1。
     */
    int open_recording(const std::string &name) const;

private:
    using Clock = std::chrono::steady_clock;
    // 手动录像走 Idle → Requested → Manual，人物事件走 Idle → Person。
    // 两条路径都在 close_clip() 清理完管线和临时文件后回到 Idle。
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
