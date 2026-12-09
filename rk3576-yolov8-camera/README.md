# RK3576 OV8858 目标检测相机

在 RK3576 上用 YOLOv8 检测 OV8858 的实时画面。默认把画好框的图像编码成 MJPEG，通过 HTTP 给电脑浏览器连续预览。

| 目录 | 内容 |
| --- | --- |
| [app/yolov8_camera/cpp](app/yolov8_camera/cpp) | C++ 构建入口、采集、检测、MJPEG 服务和 RKNN 推理源码 |
| [app/yolov8_camera/model](app/yolov8_camera/model) | 已转换的 RKNN 模型、类别表和测试图 |
| [3rdparty](3rdparty) | 随工程提供的 ARM64 RKNN、RGA、TurboJPEG 和 STB 依赖 |
| [utils](utils) | Model Zoo 的图像、画框和文件工具 |
| [docs](docs) | Model Zoo YOLOv8 说明与编译指南 |

## 在 WSL 编译

在工程根目录运行下面这条命令。默认只需要 CMake、Make 和 `aarch64-linux-gnu-gcc/g++`。

```sh
bash build-linux.sh -t rk3576 -a aarch64 -d yolov8_camera
```

产物在 `install/rk3576_linux_aarch64/yolov8_camera/`。把这个目录整体复制到开发板，执行 [应用运行说明](app/yolov8_camera/README.md)。默认构建直接用 V4L2 和工程内的 TurboJPEG，板端驱动需要提供支持 NV12 的摄像头采集节点和可用的 RKNN NPU。

## 上游参考

- [Model Zoo YOLOv8 原始说明](docs/model-zoo-yolov8/README.md)
- [Model Zoo 中文编译指南](docs/Compilation_Environment_Setup_Guide_CN.md)
- [Model Zoo 英文编译指南](docs/Compilation_Environment_Setup_Guide.md)

需要重新转换模型时，从外层完整 Model Zoo 使用原来的 Python 脚本。将新的 RK3576 `.rknn` 和它匹配的类别表放进 `app/yolov8_camera/model/` 后重新打包。
