#pragma once

class Detector;
class EventRecorder;
class LiveOutput;

/**
 * @brief 在 TCP 8080 端口处理网页、单路 MJPEG 预览及可选的录像请求。
 *
 * 调用线程处理 HTTP 请求。采集线程发布最新 JPEG，预览线程负责发送。
 * 收到退出信号后，服务等待工作线程结束再返回。
 *
 * @param[in] device V4L2 设备路径，在服务运行期间须保持有效。
 * @param[in,out] detector 已初始化的检测器，由调用方持有。
 * @param[in] recordings_directory 录像目录。传 nullptr 时仅在有观众时采集。
 * @param[in,out] live 可选的直播输出，由调用方持有到服务退出。
 * @return 正常退出返回 true，初始化或监听失败返回 false。
 */
bool run_mjpeg_server(const char *device, Detector &detector,
                      const char *recordings_directory = nullptr, LiveOutput *live = nullptr);
