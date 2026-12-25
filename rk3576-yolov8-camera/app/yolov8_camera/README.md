# YOLOv8 相机应用

[架构说明](../../docs/architecture.md)介绍模块职责与资源生存期。[工程 README](../../README.md)提供完整主机检查命令。下文保留单项测试的调试命令。

## 浏览器连续预览

在开发板终端进入从 WSL 复制来的部署目录，执行：

```sh
./yolov8_camera model/yolov8.rknn /dev/video11 --mjpeg
```

电脑与开发板连在同一个局域网。用 `hostname -I` 查询板子地址，在电脑浏览器打开 `http://板子IP:8080/`。页面打开后开始采集，浏览器会持续刷新带检测框的画面。默认支持一个观看连接，按 `Ctrl+C` 停止服务。

页面加载和出错重连时都会给流地址加时间戳，避免浏览器复用同一 URL 的旧 MJPEG 响应；连接失败后约 2.5 秒重试，不需要勾选 DevTools 的“禁用缓存”。

程序请求 ISP 的 1280×720 NV12 输出，以驱动实际返回的分辨率为准。节点编号变化时，用 `v4l2-ctl --list-devices` 查找 `rkisp_mainpath` 对应的设备。

## 谁决定何时采集

用下面的表格检查[组合模式](../../docs/architecture.md)的开关流行为。等待服务检测到断开后再判断是否停采。

| 组合模式 | 取帧和检测 | 预览 JPEG | 直播 H.264 | 录像 |
| --- | --- | --- | --- | --- |
| `--mjpeg --rtsp`，无人观看 | 暂停 | 否 | 否 | 关闭 |
| `--mjpeg --rtsp`，只开网页 | 继续 | 是 | 否 | 关闭 |
| `--mjpeg --rtsp`，只开 VLC | 继续 | 否 | 是 | 关闭 |
| `--mjpeg --rtsp`，两边都看 | 继续 | 是 | 是 | 关闭 |
| `--events --rtsp` | 持续检测 | 网页观看时 | 直播请求时 | 手动或事件触发 |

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

## 验收相机 RGB 缓冲区

用同一块板、摄像头、模型、分辨率和场景。先按[工程说明](../../README.md#改动后的本机检查)运行主机测试。以下两轮分别放在新的部署目录，保留旧程序作对照。每轮只启动一个相机进程，记录程序版本、参数、开流顺序、运行时长和完整日志。改动依据见[决策 0007](../../docs/decisions/0007-camera-rgb-buffer.md)。

### 第一步，复测 RGA 转色和 CPU 缩放

在 WSL 工程根目录运行，先设置 `RK3576_SYSROOT`。使用独立构建目录，只有 C 源文件定义 `DISABLE_RGA`，相机的 C++ 转色仍优先走 RGA。本轮去掉实验版逐帧检查，保留页对齐和预留空间。

```sh
(
    set -eu
    build="$PWD/build/rgb-cpu-letterbox"
    cmake -S "$PWD/app/yolov8_camera/cpp" -B "$build" \
        -DCMAKE_BUILD_TYPE=Release -DENABLE_RTSP=ON -DENABLE_RECORDING=ON \
        -DCMAKE_TOOLCHAIN_FILE="$PWD/cmake/rk3576-linux-aarch64.cmake" \
        -DRK3576_SYSROOT="${RK3576_SYSROOT:?请设置 ARM64 sysroot}" \
        -DCMAKE_C_FLAGS:STRING=-DDISABLE_RGA -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
    cmake --build "$build" --parallel 4
    cmake --install "$build" --prefix "$PWD/install/yolov8_camera-rgb-cpu-letterbox"
)
```

传输整个 `install/yolov8_camera-rgb-cpu-letterbox` 目录，在板端该目录内运行。

```sh
unset YOLOV8_COLOR_CONVERT
./yolov8_camera model/yolov8.rknn /dev/video11 --mjpeg --rtsp
```

先确认同一轮有 `[camera] NV12 -> RGB: RGA` 和 `convert image use cpu`。前者属于相机转色，后者属于模型缩放补边。打开浏览器和 VLC，维持两端同时播放至少 5 分钟，再交换接入顺序复测。中途降级到 CPU 的轮次不能计入 RGA 验收。若再次出现堆错误、进程中止或画面失效，记录首次异常前后的日志和调用栈，暂停下一步。

### 第二步，恢复默认缩放路径

按[组合版构建步骤](#同时预览录像和直播)使用 `build-linux.sh`，保持 RTSP 和录像功能开启。使用普通版的独立构建目录，避免带入上一步的 C 编译选项。模型缩放按原逻辑选择硬件或 CPU。以下次数和时长是本次验收目标，实际结果另记。

| 场景 | 通过条件 |
| --- | --- |
| `--mjpeg --rtsp` 单客户端 | 仅浏览器、仅 VLC 各 10 分钟，独立出首帧，检测框和画面持续更新。单独启动 `--rtsp` 会走另一条采集路径，不能代替此项 |
| 两种接入顺序 | 先浏览器和先 VLC 各双路播放至少 30 分钟，关闭任一端，另一端继续更新 |
| 反复打开和关闭 | 在同一进程内让两端全部断开再重连 20 次，确认可重新开流。另做 20 次进程停止和重启，相机和端口均可复用 |
| 录像并发 | 按[板端验收](#板端验收)使用 `--events --rtsp` 录制 10 段 MP4。逐段完整回放，时长接近 10 秒，断开客户端后画面仍更新，完成后无残留临时片段 |
| CPU 对照 | 给双路启动命令加 `YOLOV8_COLOR_CONVERT=cpu`，确认 CPU 模式提示和两端画面正常。强制 CPU 仅验证该路径，未模拟运行中硬件失败 |
| 长时间运行 | 取消强制 CPU，双路连续播放至少 2 小时。按[稳定性步骤](#多客户端和运行稳定性)记录同负载样本，无持续内存增长、非预期停流、堆错误或进程中止 |

性能在普通版、1280×720、相机 15 FPS、RGA 转色、双路稳定观看时比较。跳过预热和重连窗口，连续保留 10 组每组 100 帧的 `[perf]`。本次目标为平均发送帧率至少 14.5 FPS，平均 `nv12_to_rgb` 不超过 3 ms，期间无转色回退。发送帧率仅代表 MJPEG，另看 VLC 是否持续播放。记录未通过或未执行的项目。即使全部通过，也只能说明在上述负载和时长内未复现。

## 单帧验证

下面的命令分别用测试图片和摄像头取一帧检测。每次输出都保存为 `out.png`。

```sh
./yolov8_camera model/yolov8.rknn model/bus.jpg
./yolov8_camera model/yolov8.rknn /dev/video11
```

## 验证模型输入复用

1. 在同一块板上用相同模型和 `bus.jpg` 对比改动前后的目标类别、数量、位置与输出图。先另存旧的 `out.png`，下次运行会覆盖它。
2. 运行 `./yolov8_camera model/yolov8.rknn /dev/video11 --mjpeg --rtsp`。先开网页，再接入 VLC。重启进程后交换顺序。两次都要检查首帧、画框和双路持续更新，全部断开后在同一进程内重连，参考[板端验收](#板端验收)。
3. 需要测耗时时，保持分辨率、场景、构建选项和客户端数一致。跳过预热组，记录同样数量的 `[perf]` 统计，分别比较 `detect` 和 FPS。记录运行时长和异常，短时间运行正常不能排除偶发崩溃。

可选检查需带调试符号的程序和 GDB。停止其他相机进程，从部署目录执行 `gdb --args ./yolov8_camera model/yolov8.rknn /dev/video11 --mjpeg`。在 GDB 中执行 `break inference_yolov8_model` 和 `run`，再打开网页触发采集。首次命中后依次执行以下命令，`continue` 后等下一帧再次命中。

```gdb
set $first = input_buffer
print input_capacity
continue
print input_buffer == $first
print input_capacity
disable
continue
```

当前 640×640 RGB 模型两次应显示 `1228800`，地址比较为真。结合[源码](cpp/detection.cpp)确认仅在启动时调整容器大小，单看地址相同也可能是分配器复用了地址。断点会暂停采集，不用这次运行测性能。

## 录像和 RTSP 如何使用 GStreamer

[main.cpp](cpp/main.cpp) 中，`--mjpeg` 和 `--events` 二选一，两者都可以追加 `--rtsp`。单独使用 `--rtsp` 时保留原来的独立采集入口。

| 模式 | 谁提供画面 | 什么时候启动 | 编码后送到哪里 |
| --- | --- | --- | --- |
| [事件录像](cpp/event_recorder.cpp) | VideoPipeline 完成检测和画框，经 `appsrc` 送入 RGB 图像 | 持续检测，手动请求或人物事件触发时开始写文件 | H.264 → MP4 封装 → 本地文件 |
| [组合模式直播](cpp/rtsp_output.cpp) | VideoPipeline 把带框 RGB 交给 `appsrc` | 播放器请求媒体时开始供帧，最后一个会话释放后结束供帧 | H.264 → RTP 打包 → RTSP 客户端 |
| [独立 RTSP 直播](cpp/rtsp_stream.cpp) | `v4l2src` 采集，检测回调在编码前画框 | 服务先监听，客户端请求媒体时创建播放管线 | H.264 → RTP 打包 → RTSP 客户端 |

三条路径使用同一个 [启动检查函数](cpp/gst_pipeline_check.h)，分别试建各自的管线后释放。检查通过只表明能创建所需组件。相机能否开流、MP4 能否完整播放、客户端能否重连仍要分别验证。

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

在 VLC 中使用 RTSP over TCP 打开 `rtsp://板子IP:8554/camera`。

### 同时预览、录像和直播

在工程根目录编译组合版。构建需要 GStreamer App 1.20 或更新版本和以上 RTSP 开发库，板上还需 `rtph264pay` 和下文列出的录像插件。WSL 交叉编译同样需要目标 sysroot。缺少所需插件或监听端口被占用时，程序会在启动时报告失败。

```sh
ENABLE_RTSP=ON ENABLE_RECORDING=ON bash build-linux.sh -t rk3576 -a aarch64 -d yolov8_camera
```

在板端部署目录中运行一条命令即可。要按需采集且不录像，把 `--events` 换成 `--mjpeg`。无需再启动第二个相机进程。

```sh
./yolov8_camera model/yolov8.rknn /dev/video11 --events --rtsp
```

### 板端验收

记录板型、系统版本、设备节点、程序参数和端口。为避免自动触发人物录像，手动测试时让镜头避开人物，确认没有正在录制的片段。使用移动物体或可见时钟判断画面是否在更新。

| 操作 | 预期行为 |
| --- | --- |
| `--mjpeg --rtsp` 启动，先不开网页，仅用 VLC 连接 | 有首帧和检测画面。断开最后一个客户端后采集停止，重连能恢复 |
| 网页和 VLC 同时观看，再关掉一端 | 另一端继续播放。先后打开两个 VLC 时，退出一个也不应中断另一个 |
| 停止上述服务，改用 `--events --rtsp`。网页开始录制 10 秒，约第 3 秒关 VLC 后重连 | 网页持续更新，VLC 能恢复，期间不应出现因断开引起的相机重开 |
| 待上一段完成，再录一段。先关 VLC，再于约第 3 秒关闭网页，10 秒后重新打开 | 列表新增一段完整手动录像。回放到结尾，确认关闭后画面仍在更新 |
| 用 Ctrl+C 停服后重新启动 | 原进程退出，端口和相机可再次使用 |
| 不勾选 DevTools 的“禁用缓存”直接刷新 `http://板子IP:8080/` | 预览持续更新；关闭标签页再打开也能重新连接 |

记录实际录像文件的时长和回放结果。有 FFmpeg 工具时，用 `ffprobe -v error -select_streams v:0 -count_frames -show_entries stream=codec_name,duration,nb_read_frames 文件名.mp4` 核对。时长应接近 10 秒，按实际帧率解释帧数。缺少板端结果时，在评审中标明未测项。

### 多客户端和运行稳定性

在同一局域网用两个播放器接入，先关闭其中一个，再关闭最后一个。重复连接、断开和手动录像，记录持续时长、客户端数、失败次数和异常日志。长时间观察时，比较相同负载下进程的内存、线程数及打开的描述符数量，确认录像能正常收尾，检查磁盘余量。记录实际测试时长，短测结果不能推断长期稳定性。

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
