#pragma once

#include "common.h"

#include <memory>

/** @brief 采集线程只查询直播需求、交付画面。连接与编码由直播模块维护。 */
class LiveOutput {
public:
    virtual ~LiveOutput() = default;

    /** @brief 已有媒体请求，包括正在等第一帧的播放器。 */
    virtual bool needs_frames() const = 0;

    /**
     * @brief 尝试发布已画框的 RGB 图像，返回前完成必要的像素复制。
     * @param[in] image 本次调用期间有效，由采集线程持有。
     * @return 本帧交给直播管线时返回 true。失败只影响本次直播输出。
     */
    virtual bool publish(const image_buffer_t &image) = 0;
};

#ifdef ENABLE_SHARED_RTSP
/** @brief 启动使用上游 RGB 图像的 RTSP 服务。启动失败时返回空指针。 */
std::unique_ptr<LiveOutput> start_rtsp_output();
#endif
