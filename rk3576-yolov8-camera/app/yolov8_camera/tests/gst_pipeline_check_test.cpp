// 只需要 GStreamer 核心开发库。故意使用不存在的插件，检查错误分支。
#include "gst_pipeline_check.h"

#include <cstdio>

int main()
{
    constexpr char valid[] = "fakesrc num-buffers=1 ! fakesink";
    if (!check_gst_pipeline(valid, "test")) {
        return 1;
    }

    // 已经建好部分组件时仍应拒绝整条错误管线。
    if (check_gst_pipeline("fakesrc ! missing_yolov8_test_plugin ! fakesink", "test")) {
        std::fprintf(stderr, "Accepted an incomplete pipeline\n");
        return 1;
    }
    if (check_gst_pipeline("missing_yolov8_test_plugin", "test")) {
        std::fprintf(stderr, "Accepted a missing plugin\n");
        return 1;
    }

    if (!check_gst_pipeline(valid, "test")) {
        std::fprintf(stderr, "Failed to check a valid pipeline after an error\n");
        return 1;
    }
    std::puts("GStreamer pipeline checks passed");
    return 0;
}
