#pragma once

#include <memory>

class Detector;

/**
 * @brief 在 8554 端口的 /camera 路径提供带检测框的 H.264 视频流，运行至主循环退出。
 *
 * RTSP 模式由 GStreamer 的 v4l2src 直接采集，独立于网页预览的采集线程。
 * 同一媒体的客户端共享采集、检测和编码管线。
 *
 * @param[in] device V4L2 设备路径，例如 /dev/video11。
 * @param[in] detector 已加载模型的检测器，媒体回调通过共享指针保持其有效。
 * @return 服务正常退出返回 true，初始化管线或监听失败返回 false。
 */
bool run_rtsp_stream(const char *device, const std::shared_ptr<Detector> &detector);
