#pragma once

#include <gst/gst.h>

#include <cstdio>

/**
 * @brief 初始化 GStreamer，试建并释放管线，提前发现缺少插件或描述错误。
 *
 * 不启动采集和编码。录像器和 RTSP 服务按各自的触发条件创建实际管线。
 * @param[in] description 模块定义的 GStreamer 管线描述。
 * @param[in] module 用于区分日志来源的模块名。
 * @return 初始化成功、管线非空且没有解析错误时返回 true。
 */
inline bool check_gst_pipeline(const char *description, const char *module)
{
    GError *error = nullptr;
    if (!gst_init_check(nullptr, nullptr, &error)) {
        std::fprintf(stderr, "[%s] Cannot initialize GStreamer: %s\n", module,
                     error ? error->message : "unknown error");
        g_clear_error(&error);
        return false;
    }

    // 解析失败时也可能返回部分建好的管线。无论成功与否，都要释放这次试建的对象。
    GstElement *trial = gst_parse_launch(description, &error);
    const bool valid = trial != nullptr && error == nullptr;
    if (trial) {
        gst_object_unref(trial);
    }
    if (!valid) {
        std::fprintf(stderr, "[%s] Cannot create pipeline: %s\n", module,
                     error ? error->message : "unknown error");
        g_clear_error(&error);
    }
    return valid;
}
