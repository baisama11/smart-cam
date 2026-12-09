# YOLOv8 相机应用

## 浏览器连续预览

在开发板终端进入从 WSL 复制来的部署目录，执行：

```sh
./yolov8_camera model/yolov8.rknn /dev/video11 --mjpeg
```

电脑与开发板连在同一个局域网。用 `hostname -I` 查询板子地址，在电脑浏览器打开 `http://板子IP:8080/`。页面打开后开始采集，浏览器会持续刷新带检测框的画面。默认支持一个观看连接，按 `Ctrl+C` 停止服务。

程序请求 ISP 的 1280×720 NV12 输出，以驱动实际返回的分辨率为准。节点编号变化时，用 `v4l2-ctl --list-devices` 查找 `rkisp_mainpath` 对应的设备。

## 单帧验证

下面的命令分别用测试图片和摄像头取一帧检测。每次输出都保存为 `out.png`。

```sh
./yolov8_camera model/yolov8.rknn model/bus.jpg
./yolov8_camera model/yolov8.rknn /dev/video11
```

## 可选的 H.264 RTSP 输出

需要用 VLC 播放时，可从工程根目录用 `ENABLE_RTSP=ON bash build-linux.sh` 构建 RTSP 版本。这一构建需要目标平台的 GStreamer、GStreamer Video 与 RTSP Server 开发库。在 WSL 交叉编译时，通过 `RK3576_SYSROOT` 指定包含这些开发库的 ARM64 sysroot。板上运行需要 `x264enc` 等 GStreamer 插件。

```sh
./yolov8_camera model/yolov8.rknn /dev/video11 --rtsp
```

在 VLC 中打开 `rtsp://板子IP:8554/camera`。
