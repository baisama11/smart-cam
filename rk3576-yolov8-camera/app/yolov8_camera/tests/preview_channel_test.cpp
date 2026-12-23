// WSL 本机测试。用帧号代替 JPEG，不需要相机、RKNN 或图像库。
#include "preview/preview_channel.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <future>
#include <memory>

struct PreviewFrame {
    int id;
};

namespace {

using namespace std::chrono;

void check(bool ok, const char *name)
{
    if (!ok) {
        std::fprintf(stderr, "FAILED: %s\n", name);
        std::exit(1);
    }
}

PreviewChannel::Frame make_frame(int id)
{
    return std::make_shared<PreviewFrame>(PreviewFrame{id});
}

void test_slow_viewer()
{
    PreviewChannel channel;
    PreviewChannel::Frame frame;
    check(!channel.wait_next(frame, milliseconds(0)) && !frame, "empty channel");

    channel.publish(make_frame(41));
    check(channel.wait_next(frame, milliseconds(0)) && frame->id == 41, "first frame");
    check(!channel.wait_next(frame, milliseconds(1)) && frame->id == 41, "no duplicate");

    // 模拟发送 41 的过程中先后到达 42 和 43。
    channel.publish(make_frame(42));
    channel.publish(make_frame(43));
    check(frame->id == 41, "frame 41 is still in use");
    check(channel.wait_next(frame, milliseconds(0)) && frame->id == 43, "skip 42");
}

void test_reconnect()
{
    PreviewChannel channel;
    channel.publish(make_frame(43));
    channel.reset();

    PreviewChannel::Frame frame;
    check(!channel.wait_next(frame, milliseconds(0)), "new viewer cannot see old frame");
    channel.publish(make_frame(44));
    check(channel.wait_next(frame, milliseconds(0)) && frame->id == 44, "fresh frame");
}

void test_stop()
{
    PreviewChannel channel;
    PreviewChannel::Frame frame;
    channel.publish(make_frame(41));
    check(channel.wait_next(frame, milliseconds(0)), "initial frame");

    auto waiting =
        std::async(std::launch::async, [&] { return channel.wait_next(frame, seconds(12)); });
    check(waiting.wait_for(milliseconds(30)) == std::future_status::timeout,
          "waiting for new frame");
    channel.stop();
    check(waiting.wait_for(seconds(1)) == std::future_status::ready, "stop wakes viewer");
    check(!waiting.get() && frame->id == 41, "stop preserves the held frame");

    channel.reset();
    channel.publish(make_frame(42));
    check(!channel.wait_next(frame, milliseconds(0)), "stopped channel stays stopped");
}

} // namespace

int main()
{
    test_slow_viewer();
    test_reconnect();
    test_stop();
    std::puts("PreviewChannel tests passed");
}
