#pragma once

#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>

struct PreviewFrame;

/**
 * @brief 在采集线程和单个预览发送线程之间交接最新帧。
 *
 * 发送线程持有手中的帧直到发送完成。新帧只替换通道中的一份缓存，
 * 因此慢连接可以跳过中间帧，网络发送也不需要持有通道的锁。
 */
class PreviewChannel {
public:
    using Frame = std::shared_ptr<const PreviewFrame>;

    /**
     * @brief 发布一帧，唤醒正在等待的发送线程。
     * @param[in] frame 已准备好的只读帧。空帧和停服后的发布会被忽略。
     */
    void publish(Frame frame);

    /**
     * @brief 等待一帧与上次不同的画面，已有新帧时直接返回。
     * @param[in,out] frame 首次传入空指针，之后保留上次取到的帧。成功时更新。
     * @param[in] timeout 最长等待时间。
     * @return 取得新帧时返回 true，超时或停服时返回 false 并保留原帧。
     */
    bool wait_next(Frame &frame, std::chrono::milliseconds timeout);

    /** @brief 新连接开始前清除上一连接的缓存。不会重新启用已停止的通道。 */
    void reset();

    /** @brief 停服时终止等待并唤醒发送线程。普通断开不调用此接口。 */
    void stop();

private:
    std::mutex mutex_;
    std::condition_variable available_;
    Frame latest_;
    bool stopped_ = false;
};
