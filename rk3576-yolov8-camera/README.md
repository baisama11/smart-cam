# RK3576 OV8858 目标检测相机

在 RK3576 上用 YOLOv8 检测 OV8858 的实时画面。默认把画好框的图像编码成 MJPEG，通过 HTTP 给电脑浏览器连续预览。

| 目录 | 内容 |
| --- | --- |
| [app/yolov8_camera/cpp](app/yolov8_camera/cpp) | C++ 构建入口、采集、检测、MJPEG 服务和 RKNN 推理源码 |
| [app/yolov8_camera/model](app/yolov8_camera/model) | 已转换的 RKNN 模型、类别表和测试图 |
| [3rdparty](3rdparty) | 随工程提供的 ARM64 RKNN、RGA、TurboJPEG 和 STB 依赖 |
| [utils](utils) | Model Zoo 的图像、画框和文件工具 |
| [docs](docs) | [应用架构](docs/architecture.md)、[工程规则](docs/engineering-rules.md)、[决策记录](docs/decisions/README.md)和上游资料 |

维护入口在 Git 仓库根目录的 [AGENTS.md](../AGENTS.md) 和 [CONTRIBUTING.md](../CONTRIBUTING.md)。以下命令从 `rk3576-yolov8-camera/` 运行。

## 在 WSL 编译

在工程根目录运行下面这条命令。默认只需要 CMake、Make 和 `aarch64-linux-gnu-gcc/g++`。

```sh
bash build-linux.sh -t rk3576 -a aarch64 -d yolov8_camera
```

产物在 `install/rk3576_linux_aarch64/yolov8_camera/`。把这个目录整体复制到开发板，执行 [应用运行说明](app/yolov8_camera/README.md)。默认构建直接用 V4L2 和工程内的 TurboJPEG，板端驱动需要提供支持 NV12 的摄像头采集节点和可用的 RKNN NPU。

## 改动后的本机检查

[主机检查脚本](scripts/check-host.sh) 在 WSL 或 Linux 上编译并运行测试，无需连接开发板。录像回归需要主机的 GStreamer App 1.20 或更新版本、Video 开发库和编解码插件。默认 ARM64 应用构建不依赖这些主机测试包。

Ubuntu 22.04 上可按需安装缺少的测试依赖。格式基准为 clang-format 14。

```sh
sudo apt-get update
sudo apt-get install --no-install-recommends -y git g++ pkg-config clang-format \
  libgstreamer1.0-dev libgstreamer-plugins-base1.0-dev \
  gstreamer1.0-plugins-base gstreamer1.0-plugins-good \
  gstreamer1.0-plugins-bad gstreamer1.0-plugins-ugly gstreamer1.0-libav
```

在 Git 工作区内运行。脚本默认用 `clang-format`，只有带版本号的命令时用 `CLANG_FORMAT=clang-format-14 bash scripts/check-host.sh`。

```sh
bash scripts/check-host.sh
```

| 检查 | 覆盖范围 |
| --- | --- |
| [preview_channel_test](app/yolov8_camera/tests/preview_channel_test.cpp) | 预览交接和停止唤醒 |
| [gst_pipeline_check_test](app/yolov8_camera/tests/gst_pipeline_check_test.cpp) | 正常与缺失插件的管线创建。两次故意缺失插件的提示是预期输出 |
| [http_test](app/yolov8_camera/tests/http_test.cpp) 与 [tcp_test](app/yolov8_camera/tests/tcp_test.cpp) | 请求、文件响应、连接和描述符管理 |
| [rgb_buffer_test](app/yolov8_camera/tests/rgb_buffer_test.cpp) | 页对齐、有效像素长度、独立实例、失败后保留原帧、反复分配和释放 |
| [video_pipeline_test](app/yolov8_camera/tests/video_pipeline_test.cpp) | 按需采集、故意注入一次读帧失败后的恢复、直播与网页断开后的实际录像 |
| clang-format | 检查应用目录内的 C++ 源文件和头文件，不写回 |

最后一项视频测试链接正式的 VideoPipeline 和 EventRecorder。模拟相机、检测器、预览与直播端点，实际进行 H.264 编码、MP4 封装和解码。约第 1 秒让直播交付失败，约第 3 秒关闭预览。检查相机没有重开，文件约 10 秒，前段黑帧之后能解码出预览断开后的白帧。临时录像在本轮检查后清理。测试不依赖固定的断开帧数。

可在工程根目录为 RGB 缓冲区单独启用 AddressSanitizer 和 UndefinedBehaviorSanitizer。此项检查主机分配、访问和释放，无法观察板端硬件写入或检测落在同一分配内的所有越界。

```sh
mkdir -p build/host-tests
g++ -std=c++11 -g -O1 -Wall -Wextra -Werror -Iapp/yolov8_camera/cpp \
    -fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=all \
    app/yolov8_camera/tests/rgb_buffer_test.cpp -o build/host-tests/rgb_buffer_asan && \
    ASAN_OPTIONS=detect_leaks=1:halt_on_error=1 ./build/host-tests/rgb_buffer_asan
```

按[相机 RGB 缓冲区验收](app/yolov8_camera/README.md#验收相机-rgb-缓冲区)单独复测组合模式。

[CI](../.github/workflows/ci.yml) 复用主机脚本，另一个任务构建并检查默认 ARM64 部署包。这两项检查不覆盖可选组合版的目标库兼容性、物理摄像头、NPU 和真实播放器。按[板端验收](app/yolov8_camera/README.md#板端验收)另外确认。单项测试的调试命令也在应用说明中。

## 上游参考

- [Model Zoo 中文编译指南](docs/Compilation_Environment_Setup_Guide_CN.md)
- [Model Zoo 英文编译指南](docs/Compilation_Environment_Setup_Guide.md)

需要重新转换模型时，从外层完整 Model Zoo 使用原来的 Python 脚本。将新的 RK3576 `.rknn` 和它匹配的类别表放进 `app/yolov8_camera/model/` 后重新打包。
