/**
 * @brief 主机回归测试。链接正式 VideoPipeline 和 EventRecorder，替换硬件与网络端点。
 * 模拟预览接通时输入黑帧，断开后输入白帧，最后从 MP4 解码验证两段画面。
 */
#include "video_pipeline.h"
#include "event_recorder.h"
#include "live_output.h"
#include "preview/preview.h"

#include <gst/app/gstappsink.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <thread>

namespace {

using namespace std::chrono;
constexpr int kFps = 15;
Preview preview;
std::atomic<int> opens{0}, closes{0}, previews{0};
std::atomic<bool> fail_read{false};
// 这两个计数只由采集线程修改，主线程在 join 后核对。
int frames = 0, detections = 0;

void check(bool ok, const char *what)
{
    if (!ok) {
        std::fprintf(stderr, "FAILED: %s\n", what);
        std::exit(1);
    }
}

template <typename Predicate>
void wait_for(Predicate ready, const char *what, int seconds_limit = 3)
{
    const auto deadline = steady_clock::now() + seconds(seconds_limit);
    while (!ready()) {
        check(steady_clock::now() < deadline, what);
        std::this_thread::sleep_for(milliseconds(10));
    }
}

// 模拟最后一名观众在需求查询之后、送帧完成之前离开。
class Viewer final : public LiveOutput {
public:
    bool needs_frames() const override
    {
        return connected.load();
    }

    bool publish(const image_buffer_t &) override
    {
        if (++received == kFps) {
            connected.store(false);
            return false;
        }
        return true;
    }

    std::atomic<bool> connected{false};
    std::atomic<int> received{0};
};

/** @brief 无录像时验证空闲、仅直播开流、最后观众离开、读帧失败后恢复。 */
void test_demand()
{
    Detector detector;
    Viewer viewer;
    std::atomic<bool> stop{false};
    VideoPipeline pipeline(detector, preview, nullptr, stop, &viewer);
    std::thread worker(&VideoPipeline::run, &pipeline, "sim");
    std::this_thread::sleep_for(milliseconds(250));
    check(opens == 0, "idle server must not open camera");

    viewer.connected = true;
    wait_for([&] { return viewer.received >= kFps && closes >= 1; }, "live-only start/stop");
    check(previews == 0, "live-only mode generated a preview");

    fail_read = true;
    preview.active = true;
    wait_for([] { return previews > 0; }, "preview did not recover after failed read");
    stop = true;
    worker.join();
    preview.active = false;
    check(opens == 3 && closes == opens, "camera restart or shutdown count");
    std::puts("Idle, RTSP demand, read recovery and shutdown passed");
}

/** @brief 实际解码保存的文件，检查时间线和预览断开前后的图像。 */
void verify_clip(const std::string &file)
{
    GError *error = nullptr;
    auto *decoder =
        gst_parse_launch("filesrc name=input ! qtdemux ! h264parse ! avdec_h264 ! videoconvert ! "
                         "video/x-raw,format=RGB ! appsink name=out sync=false max-buffers=4",
                         &error);
    check(decoder && !error, error ? error->message : "create decoder");
    auto *input = gst_bin_get_by_name(GST_BIN(decoder), "input");
    auto *out = gst_bin_get_by_name(GST_BIN(decoder), "out");
    g_object_set(input, "location", file.c_str(), nullptr);
    check(gst_element_set_state(decoder, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE,
          "start decoder");

    int before = 0, after = 0;
    GstClockTime end = 0;
    while (auto *sample = gst_app_sink_try_pull_sample(GST_APP_SINK(out), 5 * GST_SECOND)) {
        auto *buffer = gst_sample_get_buffer(sample);
        check(GST_BUFFER_PTS_IS_VALID(buffer) && GST_BUFFER_DURATION_IS_VALID(buffer),
              "missing decoded timestamp");
        end = GST_BUFFER_PTS(buffer) + GST_BUFFER_DURATION(buffer);
        guint8 pixel = 0;
        check(gst_buffer_extract(buffer, 0, &pixel, 1) == 1, "read decoded pixel");
        if (pixel > 200) {
            ++after;
        } else {
            check(pixel < 50 && after == 0, "unexpected frame or preview state reversal");
            ++before;
        }
        gst_sample_unref(sample);
    }
    check(gst_app_sink_is_eos(GST_APP_SINK(out)), "decoder timeout");
    gst_element_set_state(decoder, GST_STATE_NULL);
    gst_object_unref(input);
    gst_object_unref(out);
    gst_object_unref(decoder);

    const double duration = double(end) / GST_SECOND;
    std::printf("MP4 %.3fs, %d decoded, %d after preview disconnect\n", duration, before + after,
                after);
    check(duration > 9.6 && duration < 10.6 && before >= 40 && after >= 80,
          "manual recording must continue after both outputs disconnect");
}

/** @brief 直播先失败，预览稍后离开，两次变化都不应重开相机或截断录像。 */
void test_recording(const char *directory)
{
    const int initial_opens = opens.load();
    const int initial_previews = previews.load();
    Detector detector;
    EventRecorder recorder;
    check(recorder.open(directory) && recorder.request_manual(), "start manual recording");
    Viewer viewer;
    viewer.connected = true;
    preview.active = true;
    std::atomic<bool> stop{false};
    VideoPipeline pipeline(detector, preview, &recorder, stop, &viewer);
    std::thread worker(&VideoPipeline::run, &pipeline, "sim");

    wait_for([&] { return !viewer.connected; }, "live failure never triggered");
    const int at_failure = previews.load();
    wait_for([&] { return previews >= initial_previews + 3 * kFps; },
             "preview stopped after RTSP failure", 5);
    check(previews > at_failure && recorder.recordings().empty(), "clip closed too early");
    preview.active = false;
    const int at_disconnect = previews.load();
    wait_for([&] { return !recorder.recordings().empty(); }, "MP4 was not published", 15);
    stop = true;
    worker.join();
    check(previews <= at_disconnect + 1, "preview kept encoding without viewers");
    check(viewer.received == kFps, "sent frames to a disconnected viewer");
    check(opens == initial_opens + 1 && opens == closes, "output failure reopened camera");
    const auto clips = recorder.recordings();
    check(clips.size() == 1, "expected a single completed recording");
    verify_clip(std::string(directory) + "/" + clips.front());
}

} // namespace

// 主机替身只实现调度器用到的接口，沿用真实头文件，避免在产品代码中引入测试分支。
bool Camera::open(const char *)
{
    width_ = 160;
    height_ = 96;
    ++opens;
    return rgb_.allocate(static_cast<std::size_t>(width_) * height_ * 3);
}

Camera::~Camera()
{
    ++closes;
}

bool Camera::read(image_buffer_t &image, CameraFrameTiming *)
{
    if (fail_read.exchange(false)) {
        return false;
    }
    std::this_thread::sleep_for(microseconds(1000000 / kFps));
    ++frames;
    std::fill_n(rgb_.data(), rgb_.size(), preview.active.load() ? 0 : 255);
    image = {width_,
             height_,
             width_,
             height_,
             IMAGE_FORMAT_RGB888,
             rgb_.data(),
             static_cast<int>(rgb_.size()),
             -1};
    return true;
}

Detector::~Detector() = default;

bool Detector::detect_and_draw(image_buffer_t &, bool, DetectionFrameTiming *, bool *person)
{
    ++detections;
    if (person) {
        *person = false;
    }
    return true;
}

void Preview::publish(const image_buffer_t &, const CameraFrameTiming &,
                      const DetectionFrameTiming &)
{
    ++previews;
}

// 此测试不创建 TurboJPEG 编码器。若意外调用其释放函数，立即报告。
int tjDestroy(tjhandle)
{
    check(false, "unexpected TurboJPEG handle");
    return -1;
}

int main(int argc, char **argv)
{
    check(argc == 2, "supply an empty recording directory");
    test_demand();
    test_recording(argv[1]);
    check(frames == detections, "expected one detection per captured frame");
    std::puts("VideoPipeline tests passed");
}
