/**
 * @file
 * @brief 加载一次检测模型，根据启动参数选择单帧检测、网页服务或 RTSP。
 *
 * 追踪浏览器画面时，从 main 进入 run_mjpeg_server，再看 VideoPipeline::run。
 * 单独的 --rtsp 由 GStreamer 采集。与网页组合使用时共用 VideoPipeline 的画面。
 */
#include "camera.h"
#include "detection.h"
#include "image_utils.h"
#include "live_output.h"
#include "mjpeg_server.h"
#ifdef ENABLE_RTSP
#include "rtsp_stream.h"
#endif

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>

namespace {

/**
 * @brief 对一张图片或摄像头的一帧做检测，将标注结果保存为 out.png。
 * @param[in] input 图片路径或 V4L2 设备路径。
 * @param[in] camera_input 为 true 时从相机取帧，否则读取图片文件。
 * @param[in,out] detector 已加载模型的检测器。
 * @return 成功写入结果图时返回 true，即使图中没有目标。
 */
bool detect_and_save(const char *input, bool camera_input, Detector &detector)
{
    image_buffer_t image{};
    Camera camera;
    const bool loaded =
        camera_input ? camera.open(input) && camera.read(image) : read_image(input, &image) == 0;
    // 文件像素交给 pixels 自动释放。相机只借出内部 RGB 缓冲区，由 camera 持有到函数结束。
    std::unique_ptr<unsigned char, decltype(&std::free)> pixels(
        camera_input ? nullptr : image.virt_addr, std::free);
    if (!loaded || !image.virt_addr || image.format != IMAGE_FORMAT_RGB888) {
        std::fprintf(stderr, "Cannot load an RGB image from %s\n", input);
        return false;
    }

    if (!detector.detect_and_draw(image, true)) {
        return false;
    }

    if (write_image("out.png", &image) <= 0) {
        std::fprintf(stderr, "Cannot write out.png\n");
        return false;
    }
    std::printf("Saved out.png (%dx%d)\n", image.width, image.height);
    return true;
}

} // namespace

/**
 * @brief 校验运行模式，创建检测器并将控制权交给对应入口。
 * @param[in] argc 包含程序名的参数个数。
 * @param[in] argv 程序名、模型路径、输入路径，可追加模式以及事件录像目录。
 * @return 单帧处理成功或服务正常结束时返回 EXIT_SUCCESS，否则返回 EXIT_FAILURE。
 */
int main(int argc, char *argv[])
{
    // --mjpeg 与 --events 选择网页模式，--rtsp 可单独运行或与其中一个组合。
    bool mjpeg = false;
    bool events = false;
    bool rtsp = false;
    const char *directory = nullptr;
    bool valid = argc >= 3;
    for (int i = 3; i < argc; ++i) {
        if (std::strcmp(argv[i], "--rtsp") == 0 && !rtsp) {
            rtsp = true;
        } else if (std::strcmp(argv[i], "--mjpeg") == 0 && !mjpeg && !events) {
            mjpeg = true;
        } else if (std::strcmp(argv[i], "--events") == 0 && !mjpeg && !events) {
            events = true;
            directory = "recordings";
            if (i + 1 < argc && std::strncmp(argv[i + 1], "--", 2) != 0) {
                directory = argv[++i];
            }
        } else {
            valid = false;
            break;
        }
    }
    if (!valid) {
        std::fprintf(stderr,
                     "Usage: %s <model.rknn> </dev/videoN or image path> "
                     "[--mjpeg | --events [recordings_directory]] [--rtsp]\n",
                     argv[0]);
        return EXIT_FAILURE;
    }

    const bool camera_input = std::strncmp(argv[2], "/dev/video", 10) == 0;
    if ((mjpeg || rtsp || events) && !camera_input) {
        std::fprintf(stderr, "Streaming requires a /dev/videoN camera device\n");
        return EXIT_FAILURE;
    }
#ifndef ENABLE_RTSP
    if (rtsp) {
        std::fprintf(stderr, "Rebuild with ENABLE_RTSP=ON to use --rtsp.\n");
        return EXIT_FAILURE;
    }
#endif

#if defined(ENABLE_RTSP) && !defined(ENABLE_SHARED_RTSP)
    if (rtsp && (mjpeg || events)) {
        std::fprintf(stderr, "Shared RTSP needs gstreamer-app-1.0 >= 1.20 at build time.\n");
        return EXIT_FAILURE;
    }
#endif
#ifndef ENABLE_RECORDING
    if (events) {
        std::fprintf(stderr, "Rebuild with ENABLE_RECORDING=ON to use --events.\n");
        return EXIT_FAILURE;
    }
#endif

    // 网页服务在返回前会等待采集线程退出，可以借用 Detector。
    // RTSP 回调需要独立持有检测器，因此这里创建 shared_ptr。
    const auto detector = std::make_shared<Detector>();
    if (!detector->open(argv[1])) {
        return EXIT_FAILURE;
    }
    if (mjpeg || events) {
        // 先启动可选直播模块，网页服务回收采集线程后再销毁它。
        std::unique_ptr<LiveOutput> live;
#ifdef ENABLE_SHARED_RTSP
        if (rtsp) {
            live = start_rtsp_output();
            if (!live) {
                return EXIT_FAILURE;
            }
        }
#endif
        return run_mjpeg_server(argv[2], *detector, directory, live.get()) ? EXIT_SUCCESS
                                                                           : EXIT_FAILURE;
    }
#ifdef ENABLE_RTSP
    if (rtsp) {
        return run_rtsp_stream(argv[2], detector) ? EXIT_SUCCESS : EXIT_FAILURE;
    }
#endif
    return detect_and_save(argv[2], camera_input, *detector) ? EXIT_SUCCESS : EXIT_FAILURE;
}
