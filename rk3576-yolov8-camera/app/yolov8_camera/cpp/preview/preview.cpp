#include "preview.h"

#include <cstdio>
#include <utility>

bool Preview::open()
{
    encoder_.reset(tjInitCompress());
    return encoder_ != nullptr;
}

void Preview::publish(const image_buffer_t &image, const CameraFrameTiming &camera_timing,
                      const DetectionFrameTiming &detection_timing)
{
    unsigned char *jpeg = nullptr;
    unsigned long size = 0;
    const auto started = std::chrono::steady_clock::now();
    const auto result = tjCompress2(encoder_.get(), image.virt_addr, image.width, 0, image.height,
                                    TJPF_RGB, &jpeg, &size, TJSAMP_420, 80, TJFLAG_FASTDCT);
    std::unique_ptr<unsigned char, decltype(&tjFree)> pixels(jpeg, tjFree);
    if (result < 0) {
        std::fprintf(stderr, "JPEG encoding failed: %s\n", tjGetErrorStr());
        return;
    }

    auto frame = std::make_shared<PreviewFrame>();
    frame->encoding = std::chrono::steady_clock::now() - started;
    frame->camera = camera_timing;
    frame->detector = detection_timing;
    frame->jpeg = std::move(pixels);
    frame->jpeg_size = size;
    channel.publish(std::move(frame));
}
