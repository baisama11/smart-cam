/**
 * @file
 * @brief 加载一次检测模型，根据启动参数选择单帧检测、网页服务或 RTSP。
 *
 * 追踪浏览器画面时，从 main 进入 run_mjpeg_server，再看 VideoPipeline::run。
 * RTSP 由 GStreamer 单独采集，也复用 Detector 的检测和绘制接口。
 */
#include "camera.h"
#include "detection.h"
#include "image_utils.h"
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
    const bool mjpeg = argc == 4 && std::strcmp(argv[3], "--mjpeg") == 0;
    const bool rtsp = argc == 4 && std::strcmp(argv[3], "--rtsp") == 0;
    const bool events = (argc == 4 || argc == 5) && std::strcmp(argv[3], "--events") == 0;
    if (argc != 3 && !mjpeg && !rtsp && !events) {
        std::fprintf(stderr,
                     "Usage: %s <model.rknn> </dev/videoN or image path> "
                     "[--mjpeg | --rtsp | --events [recordings_directory]]\n",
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
        std::fprintf(stderr,
                     "This build uses --mjpeg. Rebuild with -DENABLE_RTSP=ON for --rtsp.\n");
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
        // 两个模式共用网页服务。传入目录才创建录像管线所需的运行环境。
        const char *directory = events ? (argc == 5 ? argv[4] : "recordings") : nullptr;
        return run_mjpeg_server(argv[2], *detector, directory) ? EXIT_SUCCESS : EXIT_FAILURE;
    }
#ifdef ENABLE_RTSP
    if (rtsp) {
        return run_rtsp_stream(argv[2], detector) ? EXIT_SUCCESS : EXIT_FAILURE;
    }
#endif
    return detect_and_save(argv[2], camera_input, *detector) ? EXIT_SUCCESS : EXIT_FAILURE;
}
