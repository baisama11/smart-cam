# YOLOv8 相机应用

## 浏览器连续预览

在开发板终端进入从 WSL 复制来的部署目录，执行：

```sh
./yolov8_camera model/yolov8.rknn /dev/video11 --mjpeg
```

电脑与开发板连在同一个局域网。用 `hostname -I` 查询板子地址，在电脑浏览器打开 `http://板子IP:8080/`。页面打开后开始采集，浏览器会持续刷新带检测框的画面。默认支持一个观看连接，按 `Ctrl+C` 停止服务。

程序请求 ISP 的 1280×720 NV12 输出，以驱动实际返回的分辨率为准。节点编号变化时，用 `v4l2-ctl --list-devices` 查找 `rkisp_mainpath` 对应的设备。

## 谁决定何时采集

[网页服务](cpp/mjpeg_server.cpp) 管理连接和线程，在观看连接建立或结束时更新 `preview.active`。[VideoPipeline](cpp/video_pipeline.cpp) 读取这个状态和录像器配置，决定何时打开或释放相机。服务退出时两种模式都会停止。

| 使用场景 | 取帧和检测 | 生成预览 JPEG | 录像 |
| --- | --- | --- | --- |
| 普通预览，没人观看 | 暂停 | 否 | 关闭 |
| 普通预览，有人观看 | 继续 | 是 | 关闭 |
| 事件模式，没人观看 | 继续 | 否 | 按需录制 |
| 事件模式，有人观看 | 继续 | 是 | 按需录制 |

从 `VideoPipeline::run()` 看整体流程。每次开流由 `capture_stream()` 创建一个 Camera，检测一次后把同一张 RGB 图像按需交给 [录像器](cpp/event_recorder.cpp) 和 [预览编码器](cpp/preview/preview.cpp)。读帧或检测失败时先释放相机、结束当前录像，仍有采集需求才重试。预览断开以服务检测到连接结束为准。

## 预览帧如何从采集线程交给发送线程

[PreviewChannel](cpp/preview/preview_channel.h) 只保留最新的一帧。采集线程压缩好 JPEG 后调用 `publish()`，发送线程通过 `wait_next()` 拿到一份只读引用，在通道锁外发送。发送第 41 帧期间若陆续发布 42 和 43，当前发送不受影响，下次取到 43。

新连接在启动发送线程前调用 `reset()` 清除上次缓存。网页断开只结束这次观看，事件模式继续为录像器供帧。整个服务关闭时主线程才调用 `stop()` 唤醒等待者，然后回收线程。

在工程根目录用帧号验证跳帧、超时、重连和退出，无需开发板或第三方图像库。

```bash
mkdir -p build
g++ -std=c++11 -Wall -Wextra -pthread -Iapp/yolov8_camera/cpp \
    app/yolov8_camera/tests/preview_channel_test.cpp \
    app/yolov8_camera/cpp/preview/preview_channel.cpp -o build/preview_channel_test
./build/preview_channel_test
```

## 对比 CPU 和 RGA 转色

普通运行时会尝试用 RGA 将 NV12 转成 RGB。板端终端出现 `[camera] NV12 -> RGB: RGA`，表示硬件已成功转换一帧。如果硬件路径不可用，程序会说明原因并继续用 CPU 转色。

做对照时，先用相同的分辨率和场景跑普通版本，再用下面的命令重启，单独把采集转色切回 CPU。

```sh
YOLOV8_COLOR_CONVERT=cpu ./yolov8_camera model/yolov8.rknn /dev/video11 --mjpeg
```

对比板端 `[perf]` 的 `nv12_to_rgb` 和 FPS，并检查浏览器画面的颜色。

## 单帧验证

下面的命令分别用测试图片和摄像头取一帧检测。每次输出都保存为 `out.png`。

```sh
./yolov8_camera model/yolov8.rknn model/bus.jpg
./yolov8_camera model/yolov8.rknn /dev/video11
```

## 录像和 RTSP 如何使用 GStreamer

[main.cpp](cpp/main.cpp) 每次启动选择一种模式。即使编译时同时启用两项功能，当前程序也不会同时录像和推送 RTSP。

| 模式 | 谁提供画面 | 什么时候启动 | 编码后送到哪里 |
| --- | --- | --- | --- |
| [事件录像](cpp/event_recorder.cpp) | VideoPipeline 完成检测和画框，经 `appsrc` 送入 RGB 图像 | 持续检测，手动请求或人物事件触发时开始写文件 | H.264 → MP4 封装 → 本地文件 |
| [RTSP 直播](cpp/rtsp_stream.cpp) | `v4l2src` 采集，检测回调在编码前画框 | 服务先监听，客户端请求媒体时创建播放管线 | H.264 → RTP 打包 → RTSP 客户端 |

两条路径使用同一个 [启动检查函数](cpp/gst_pipeline_check.h)，分别试建各自的管线后释放。检查通过只表明能创建所需组件。相机能否开流、MP4 能否完整播放、客户端能否重连仍要分别验证。

在安装 GStreamer 核心开发库的 WSL 中，从工程根目录运行自测。测试故意触发两次缺少插件的错误，最后应输出 `GStreamer pipeline checks passed`。

```bash
mkdir -p build
g++ -std=c++11 -Wall -Wextra -Iapp/yolov8_camera/cpp \
    app/yolov8_camera/tests/gst_pipeline_check_test.cpp \
    $(pkg-config --cflags --libs gstreamer-1.0) -o build/gst_pipeline_check_test
./build/gst_pipeline_check_test
```

## 可选的 H.264 RTSP 输出

需要用 VLC 播放时，可从工程根目录用 `ENABLE_RTSP=ON bash build-linux.sh` 构建 RTSP 版本。这一构建需要目标平台的 GStreamer、GStreamer Video 与 RTSP Server 开发库。在 WSL 交叉编译时，通过 `RK3576_SYSROOT` 指定包含这些开发库的 ARM64 sysroot。板上运行需要 `x264enc` 等 GStreamer 插件。

```sh
./yolov8_camera model/yolov8.rknn /dev/video11 --rtsp
```

在 VLC 中打开 `rtsp://板子IP:8554/camera`。

## 人物事件录像与网页回放

录像版需要 GStreamer 1.20 或更新版本，以及板端的 `x264enc`、`videoconvert`、`h264parse`、`mp4mux` 插件。在鲁班猫的工程根目录编译，或在 WSL 构建时设置 `RK3576_SYSROOT`，指向含 ARM64 GStreamer App 和 Video 开发库的目标 sysroot。

```sh
ENABLE_RECORDING=ON bash build-linux.sh -t rk3576 -a aarch64 -d yolov8_camera
cd install/rk3576_linux_aarch64/yolov8_camera
./yolov8_camera model/yolov8.rknn /dev/video11 --events
```

`--events` 启动后持续采集和识别，关闭浏览器也能录像。连续三帧检测到人后开始录制，最后一次检测到人三秒后结束，持续事件按最长约 60 秒生成新片段。录像保存到当前目录的 `recordings/`，也可以在 `--events` 后传入已存在或可创建的目录。录像文件名使用 UTC 时间，包含 `person` 或 `manual`。

打开 `http://板子IP:8080/`，可看实时预览、按「录制 10 秒」手动录制、查看已保存的录像并回放。程序每次只录一段，退出时用 `Ctrl+C` 让当前文件完成封装。历史录像由用户管理。

可以先关掉浏览器，在摄像头前走过并离开三秒，再打开网页检查 `person` 录像。另用手动按钮录一段，并用 `ffprobe` 确认视频编码和时长。

## HTTP 模块与本地自测

从 [mjpeg_server.cpp](cpp/mjpeg_server.cpp) 的 `handle_client()` 看请求如何分发。[network/http.cpp](cpp/network/http.cpp) 借用套接字，读取请求头、解析方法和路径，再按需发送响应。每条连接处理一次请求，`POST /record` 仅触发录像，无需等待正文。

录像文件由录像器打开。[network/http_file.cpp](cpp/network/http_file.cpp) 根据 `Range` 选择发送区间，`HEAD` 请求只返回响应头。此文件仅在启用录像时参与相机编译。

在 WSL 的相机工程根目录运行以下命令。测试使用本地套接字和临时文件，覆盖预览重连、请求头长度边界、二进制响应和分段回放，无需开发板、模型或 GStreamer。

```bash
mkdir -p build
g++ -std=c++11 -Wall -Wextra -DENABLE_RECORDING -Iapp/yolov8_camera/cpp \
    app/yolov8_camera/tests/http_test.cpp app/yolov8_camera/cpp/network/http.cpp \
    app/yolov8_camera/cpp/network/http_file.cpp -o build/http_test
./build/http_test
```

### 套接字的关闭责任

[network/tcp.cpp](cpp/network/tcp.cpp) 负责监听、等待连接和设置发送超时。主线程始终持有监听套接字。每次接受连接后，[UniqueFd](cpp/unique_fd.h) 用移动语义转交客户端描述符，`get()` 只借出编号。

- 普通请求由 `handle_client()` 持有连接，响应结束或提前返回时自动关闭。
- 预览请求通过 `std::move` 将同一个描述符交给发送线程，线程退出时自动关闭。已有预览时，新请求收到 503。

在工程根目录运行以下命令。测试在本机回环地址使用临时端口，检查移动、重复连接、跨线程发送和空闲退出。

```bash
mkdir -p build
g++ -std=c++11 -Wall -Wextra -pthread -Iapp/yolov8_camera/cpp \
    app/yolov8_camera/tests/tcp_test.cpp app/yolov8_camera/cpp/network/tcp.cpp -o build/tcp_test
timeout 8s ./build/tcp_test
```
