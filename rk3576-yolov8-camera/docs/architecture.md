# 相机应用架构

先按启动参数选路径，再沿着一帧图像找负责人。[运行命令与验收场景](../app/yolov8_camera/README.md)放在应用目录，[评审规则 E13 至 E19](engineering-rules.md)约束相机数据流。

## 三个入口

[main.cpp](../app/yolov8_camera/cpp/main.cpp) 解析参数并加载一次模型。

| 启动方式 | 谁采集 | 谁消费画面 |
| --- | --- | --- |
| 不带服务参数 | 图片文件或 Camera 取一帧 | 单帧检测后写入图片 |
| `--mjpeg` 或 `--events`，可追加 `--rtsp` | VideoPipeline 内的 Camera | 网页、可选录像器、可选直播器 |
| 仅 `--rtsp` | [独立 RTSP](../app/yolov8_camera/cpp/rtsp_stream.cpp) 管线的 v4l2src | 管线回调检测画框，再编码推流 |

同一进程只走一条路径。网页和 VLC 同时观看时用组合参数，避免启动两个进程争用设备。

## 组合模式下的一帧

```text
V4L2 设备 → Camera 取 NV12，转成 RGB → Detector 推理和画框
                                              │
                                   VideoPipeline 分发
                    ┌─────────────────────────┼──────────────────────┐
               EventRecorder               Preview               LiveOutput
              RGB + 人物标志                 RGB                     RGB
                    ↓                         ↓                       ↓
            appsrc → H.264                 JPEG                 appsrc → H.264
                    ↓                         ↓                       ↓
                   MP4                 PreviewChannel             RTP / RTSP
                                              ↓                       ↓
                                         浏览器预览                  VLC
```

各路复用检测结果，录像与直播各自编码。交付调用在同一采集线程中依次执行。独立判断需求能隔离一次送帧失败，某一路同步操作耗时过长仍可能拖慢整个循环。

| 模块 | 输入与输出 | 责任边界 |
| --- | --- | --- |
| [Camera](../app/yolov8_camera/cpp/camera.cpp) | V4L2 缓冲 → 紧密排列的 RGB888 | 管理设备、映射和转色。下次读取会复用 RGB 内存 |
| [Detector](../app/yolov8_camera/cpp/detection.cpp) | RGB → 原图画框，可选人物标志 | 管理推理和后处理，调用成功与检测到人分开表达 |
| [VideoPipeline](../app/yolov8_camera/cpp/video_pipeline.cpp) | 各路需求和停止标志 → 开关相机、检测、逐路交付 | 汇总需求和恢复采集，不解析 HTTP 或编码 |
| [Preview](../app/yolov8_camera/cpp/preview/preview.cpp) | RGB → JPEG 和本帧耗时 | 同步压缩并发布到只保留最新帧的通道 |
| [EventRecorder](../app/yolov8_camera/cpp/event_recorder.cpp) | 人物标志、手动请求和 RGB → 已封装的 MP4 | 管理触发、时间戳和收尾。半成品不进入回放列表 |
| [LiveOutput](../app/yolov8_camera/cpp/live_output.h) | 直播需求与 RGB → 本次交付结果 | [RTSP 实现](../app/yolov8_camera/cpp/rtsp_output.cpp)管理媒体会话和直播编码，成功交付不保证客户端已显示 |
| [网页服务](../app/yolov8_camera/cpp/mjpeg_server.cpp) | 连接和请求 → 响应、预览发送和录像请求 | 管理工作线程与观看状态，借用检测器和可选直播器 |

## 谁在什么时候持有资源

1. 主线程准备服务，网页服务创建采集线程。有预览连接时，发送线程持有该连接及正在发送的 JPEG 引用。发送期间不占用通道锁。
2. 采集线程按需创建 Camera。事件模式一直需要检测。普通模式由浏览器或直播的媒体请求触发，最后一项需求消失后释放相机。
3. [Detector](decisions/0006-detector-input-buffer.md) 在启动时分配一帧模型输入空间。每次在同一把锁内写入缩放补边后的像素并完成同步推理和解码，随后在锁外把结果画到原图上。模型输入由检测器析构时释放。
4. Camera 将 NV12 转入私有的 [RgbBuffer](../app/yolov8_camera/cpp/rgb_buffer.h)，再把 V4L2 缓冲归还驱动。像素按页对齐，两端预留空间不计入图像长度。开流时分配，转色回退到 CPU 时继续复用，关流时先释放 RGA 句柄再释放存储。下次取帧前须用完或复制借出的像素。录像和组合直播用 [copy_rgb_frame](../app/yolov8_camera/cpp/gst_rgb_frame.h) 在返回前复制像素，供异步编码。直播会话用锁交接引用，复制与推送在锁外。
5. 停服时主线程设置退出标志并唤醒预览等待者。采集循环结束时释放相机、收尾录像。网页服务等待采集和发送线程退出，返回后再销毁组合直播服务。

## 发生故障时先看哪里

| 现象 | 首先检查 | 需要保留的行为 |
| --- | --- | --- |
| 预览关闭 | 发送线程与 `preview.active` | 不再压缩新预览，有其他需求就继续采集 |
| 直播查询后断开 | `LiveOutput::publish()` 与会话状态 | 仅本次直播交付失败，保留其他输出 |
| 所有输出都停了 | `Camera::read()`、检测返回值和停止标志 | 上游读帧或检测失败时收尾录像，仍有需求才退避重开 |
| 启动直接退出 | 模式开关、依赖、插件和端口 | 初始化失败要报告，不能推断服务已启动 |

设计依据见[调度职责](decisions/0001-video-pipeline.md)、[预览策略](decisions/0002-preview-latest-frame.md)、[媒体框架](decisions/0003-gstreamer-integration.md)、[共享采集](decisions/0004-shared-capture.md)、[故障隔离](decisions/0005-output-failure-isolation.md)和[相机 RGB 存储](decisions/0007-camera-rgb-buffer.md)。
