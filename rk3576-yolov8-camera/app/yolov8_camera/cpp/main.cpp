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

// 读取一张图片或从相机取一帧，检测并画框后保存为 out.png。
// 文件输入的像素由这里释放。相机输入的像素由 Camera 管理。
bool detect_and_save(const char *input, bool camera_input, Detector &detector)
{
    image_buffer_t image{};
    Camera camera;
    const bool loaded =
        camera_input ? camera.open(input) && camera.read(image) : read_image(input, &image) == 0;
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

// 解析模型和输入参数，初始化一次检测器，再进入单帧或推流模式。
int main(int argc, char **argv)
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

    const auto detector = std::make_shared<Detector>();
    if (!detector->open(argv[1])) {
        return EXIT_FAILURE;
    }
    if (mjpeg || events) {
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
