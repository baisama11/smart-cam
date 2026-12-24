#pragma once

#include <gst/rtsp-server/rtsp-server.h>

/** @brief 独立采集和共享采集共用的 RTSP 监听与连接管理。 */
class RtspServer {
public:
    RtspServer() = default;
    ~RtspServer();
    RtspServer(const RtspServer &) = delete;
    RtspServer &operator=(const RtspServer &) = delete;

    /**
     * @brief 挂载 /camera 并开始监听。调用方负责运行 GLib 主循环。
     * @param[in] factory 接管媒体工厂的所有权，包括监听失败时。
     */
    bool listen(GstRTSPMediaFactory *factory);

private:
    GstRTSPServer *server_ = nullptr;
    guint listener_ = 0;
};
