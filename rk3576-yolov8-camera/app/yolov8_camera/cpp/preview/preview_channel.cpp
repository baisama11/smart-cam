#include "preview_channel.h"

#include <utility>

void PreviewChannel::publish(Frame frame)
{
    if (!frame) {
        return;
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (stopped_) {
            return;
        }
        latest_.swap(frame);
    }
    available_.notify_one();
    // 被替换的旧帧随局部变量 frame 在锁外释放。
}

bool PreviewChannel::wait_next(Frame &frame, std::chrono::milliseconds timeout)
{
    std::unique_lock<std::mutex> lock(mutex_);
    const bool ready = available_.wait_for(
        lock, timeout, [&] { return stopped_ || (latest_ && latest_ != frame); });
    if (!ready || stopped_) {
        return false;
    }

    // 先取得自己的引用，再解锁。之后即使采集线程更新缓存，当前帧依然有效。
    Frame next = latest_;
    lock.unlock();
    frame = std::move(next);
    return true;
}

void PreviewChannel::reset()
{
    Frame old;
    std::lock_guard<std::mutex> lock(mutex_);
    latest_.swap(old);
}

void PreviewChannel::stop()
{
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stopped_ = true;
    }
    available_.notify_all();
}
