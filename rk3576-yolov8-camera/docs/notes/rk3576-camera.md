# RK3576 摄像头链路笔记

> 原始测量对应 `b9b18a2`（RGA 转色 + 采集超时重开）。第 5、6 节补充了当前实现，历史性能数据没有重新测量。
> 板卡：LubanCat（RK3576）+ OV8858，路径 `/dev/video11`

## 1. 系统概览

```
OV8858 ──MIPI──▶ csi2-dphy1 ──▶ mipi1-csi2 ──▶ rkcif-mipi-lvds1 ──▶ rkisp-vir1 ──▶ /dev/video11
        sensor                 物理层          CSI 控制器              CIF + ISP          V4L2 节点
```

- sensor 当前输出 **3264×2448 @ 15fps**（`dmesg` 可见 `ov8858_s_stream: on, 3264x2448@15`）；
- 应用向 ISP 请求 **1280×720 NV12**，由 ISP 缩放；
- 因此**整条链路的帧率上限是 15fps**，与应用处理快慢无关。要上 30fps 必须先把 sensor 切到 720p 模式。

相关：`media-ctl -p -d /dev/media0` 可看各实体当前格式，`v4l2-ctl --list-devices` 查节点号。

## 2. 数据格式

相机侧输出 **NV12（YUV420SP）**：先一整块 Y 平面，再一块交错的 UV 平面。

```
Y 平面：stride × height 字节（stride 是行步长，可能大于 width）
UV 平面：stride × (height/2) 字节，U、V 交错，两个像素共用一组 UV
总大小 ≈ width × height × 1.5
```

- 每像素 1.5 字节，1280×720 = 1.38 MB/帧；
- 转成 RGB888 后 3 字节/像素，1280×720 = 2.76 MB/帧。

**色彩空间**：V4L2 会报告 `colorspace` / `ycbcr_enc` / `quantization`，代码据此选 BT.601 还是 BT.709、limited 还是 full range（`camera.cpp` 里 `bt709_`、`full_range_` 两个标志）。

## 3. 为什么必须转色

下游三个环节都只认 RGB888：

| 环节 | 位置 | 说明 |
|---|---|---|
| RKNN 推理 | `yolov8.cc` 的 `convert_image_with_letterbox` | 模型在 RGB 图上训练，输入 NHWC RGB |
| 画框 | `detection.cpp` → `draw_rectangle` | RGB888 分支按 3 字节写像素 |
| JPEG | `tjCompress2(..., TJPF_RGB, ...)` | TurboJPEG 只接 RGB/灰度 |

所以每帧必须把 1.38 MB 的 NV12 变成 2.76 MB 的 RGB888。问题不是"要不要转"，而是"在哪转"：CPU 还是 RGA。实测 CPU 14–17 ms，RGA 2.1–2.4 ms。

## 4. V4L2 采集

代码：[camera.cpp](../../app/yolov8_camera/cpp/camera.cpp) 的 `Camera::open()` / `Camera::read()`。

打开序列：

1. `open(device, O_RDWR | O_NONBLOCK | O_CLOEXEC)`
2. `VIDIOC_QUERYCAP`：判断单平面 `VIDEO_CAPTURE` 还是多平面 `VIDEO_CAPTURE_MPLANE`
3. `VIDIOC_S_FMT`：请求 1280×720 NV12，**以驱动实际返回为准**
4. `VIDIOC_REQBUFS`：申请 4 个 MMAP 缓冲
5. 每个缓冲 `VIDIOC_QUERYBUF` → `mmap` → `VIDIOC_QBUF` 入队
6. `init_rga_conversion()`（见第 5 节）
7. `VIDIOC_STREAMON`

取帧：

1. `poll(fd, 3000)` 等可读，超时记为 `timed_out_`
2. `VIDIOC_DQBUF` 取出一帧
3. 校验：`bytesused`、`data_offset`、是否够一帧（`V4L2_BUF_FLAG_ERROR`）
4. 转色
5. `VIDIOC_QBUF` 立刻归还（不等推理结束）

注意点：

- **stride ≠ width 是常态**，按行读时必须用 `stride` 定位；
- 多平面设备要用 `plane_fmt[0].bytesperline` 和 `m.planes`；
- 取帧失败时（尤其是 `buffer.index` 越界）目前直接返回，不归还缓冲——已知小问题，见待办。

## 5. RGA 转色

### 5.1 是什么

RGA（Raster Graphic Accelerator）是瑞芯微 SoC 里的 2D 图形硬件，能做：格式转换、缩放、裁剪、旋转、镜像、拷贝、alpha 混合、填充/画矩形。**画框也能做（`imrectangle`），但画文字不行**。

### 5.2 用到的 API（librga im2d 接口）

头文件 `im2d.h`，静态库 `3rdparty/librga/Linux/aarch64/librga.a`。

| API | 作用 |
|---|---|
| `importbuffer_virtualaddr(va, size)` | 把普通内存注册成 RGA 句柄 |
| `VIDIOC_EXPBUF`（V4L2 ioctl，非 RGA API） | 把采集缓冲导出成 dma-buf fd |
| `importbuffer_fd(fd, size)` | 把 dma-buf 注册成 RGA 句柄（零拷贝） |
| `wrapbuffer_handle(handle, w, h, fmt, wstride, hstride)` | 构造 `rga_buffer_t` 描述 |
| `imcvtcolor(src, dst, 源格式, 目标格式, mode, sync)` | 执行转色，`sync=1` 阻塞等待 |
| `imStrError(status)` | 错误码转文字 |
| `releasebuffer_handle(handle)` | 释放句柄 |

### 5.3 代码结构

当前 Camera 在开流时分配 [RgbBuffer](../../app/yolov8_camera/cpp/rgb_buffer.h)。1280×720 的有效区为 2,764,800 字节。页对齐只改变起点，两侧预留空间不算入行跨度或有效长度。RGA 和 CPU 写入同一有效区，回退时仍保留像素，关流才释放。详见[决策 0007](../decisions/0007-camera-rgb-buffer.md)。

- `init_rga_conversion()`：只在 `open()` 时执行一次。输出 `rgb_` 用 `importbuffer_virtualaddr` 注册；每个采集缓冲 `VIDIOC_EXPBUF` → `importbuffer_fd`；任一步失败就回滚并整场用 CPU。
- `convert_rgb_rga()`：每帧一次。用真实 `stride_` 包装源缓冲，目标按宽度紧密排列；按 `bt709_`/`full_range_` 选 `IM_YUV_TO_RGB_*` 模式。
- `release_rga_conversion()`：`close()`、析构、运行时降级时调用。

### 5.4 关键行为与限制

- **只在 `offset == 0` 时走 RGA**：句柄绑定 DMA-BUF 起点，`data_offset` 非 0 会读错，此时打印提示并降级；
- `imcvtcolor` 失败后释放转色句柄，本次开流后续帧使用 CPU。重新开流时会重新选择转色方式。
- **`sync=1` 每帧同步等待**，不能和推理/编码流水重叠；
- **BT.709 + full range 被排除**（保守做法，RGA 其实支持）；
- 强制 CPU：`YOLOV8_COLOR_CONVERT=cpu ./yolov8_camera ...`；
- 验证是否生效：日志出现 `[camera] NV12 -> RGB: RGA`。

## 6. 推理链路

```
相机 NV12 ──转色──▶ RGB888 ──letterbox(缩放+补边)──▶ 640×640 ──RKNN──▶ 后处理(NMS) ──▶ 画框(CPU) ──▶ JPEG
```

- letterbox 把 1280×720 按比例缩到模型输入尺寸，空白处填 114；
- 后处理把坐标按 `letter_box` 的 `scale` 和 `x_pad/y_pad` 还原回原图；
- 画框是 CPU 逐像素写，框数量少，开销很小；
- 组合模式下采集线程完成取帧、转色、推理、画框和按需分发。预览发送使用独立线程，详见[架构说明](../architecture.md)。

采集转色和模型缩放可以分别使用 RGA。`YOLOV8_COLOR_CONVERT=cpu` 只控制 Camera。默认构建的 [image_utils.c](../../utils/image_utils.c) 在满足条件时尝试 RGA 缩放补边，失败可回退 CPU。仅在 C 源文件编译时定义 `DISABLE_RGA` 可单独切换模型缩放。对照时按[验收步骤](../../app/yolov8_camera/README.md#验收相机-rgb-缓冲区)分别检查两条路径。

## 7. 性能

`[perf]` 每 100 帧打印一次，字段含义：

```
[perf] 100 frames | 15.0 FPS | avg ms: camera_wait 16.5, nv12_to_rgb 2.3,
       detect_draw 30.4, jpeg 16.5, send 0.14
```

- `camera_wait`：poll 等帧时间（相机 15fps 时约 16ms 属正常，若接近 3000 说明断流）
- `nv12_to_rgb`：转色耗时
- `detect_draw`：letterbox + 推理 + 后处理 + 画框（未拆分）
- `jpeg`：编码
- `send`：发送

实测（1280×720，同一场景）：

| 阶段 | CPU 转色 | RGA 转色 |
|---|---|---|
| nv12_to_rgb | 14.6–17.5 ms | 2.1–2.4 ms |
| detect_draw | 23.9–26.4 ms | 29.7–31.3 ms |
| jpeg | 14.8–17.3 ms | 16.3–16.8 ms |
| camera_wait | 7.7–11.5 ms | 16.2–17.7 ms |
| 单帧处理合计 | 57.7 ms | 49.4 ms |
| FPS | 15.0 | 15.0 |

结论：

- 转色省了约 14 ms，但 `detect_draw` 反而慢约 5 ms（猜测与 CPU 调频/缓存有关，未验证）；
- 净省约 8 ms；
- **FPS 不变**，因为相机只有 15fps，省下的时间体现为空闲等待。

优化优先级：detect_draw（letterbox 可换 RGA `imresize`）> jpeg（降质量/并行）> 转色（已经很好）。

## 8. 故障排查手册

| 现象 | 命令 | 结论 |
|---|---|---|
| 画面冻结、日志刷 `Timed out waiting for a camera frame` | `dmesg -T \| tail -80` | 看是 ISP、CSI 还是 sensor 层 |
| `MIPI_CSI2 ERR1/ERR2: fs/fe mis、f_seq、ecc、crc` | — | **链路层错误**：排线/接触、供电、lane 配置、sensor 模式超出余量 |
| `rkisp_stream_stop ... timeout` | — | ISP 卡死，重开 `/dev/video11` 无效，**只能重启** |
| 怀疑设备本身不出帧 | `v4l2-ctl -d /dev/video11 --stream-mmap=4 --stream-count=600 --stream-to=/dev/null` | 正常应持续打印 `<` 和 fps；无输出=卡在等帧 |
| 判断"卡住"还是"慢" | `timeout 5 v4l2-ctl ... ; echo $?` | `124` = 5 秒一帧都没拿到 |
| 想排除 RGA/EXPBUF | `YOLOV8_COLOR_CONVERT=cpu ./yolov8_camera ...` | 若 CPU 模式稳定、RGA 模式挂，问题在 EXPBUF/RGA 路径 |
| 查链路格式 | `media-ctl -p -d /dev/media0` | 看 sensor 模式与 ISP 输出格式 |
| 确认没有进程占用 | `fuser -v /dev/video11` | 被占用时 v4l2-ctl 会报 busy |

注意：`v4l2-ctl --stream-mmap` 正常一定有输出（每帧一个 `<`，每秒一行 fps），长时间无输出就是设备不出帧，不是"命令没反应"。

## 9. 踩坑记录

- **`bus.jpg` 被 `*.jpg` 忽略**：根 `.gitignore` 的 `*.jpg` 会连测试图一起忽略，但它被 `CMakeLists.txt` 的 `install(FILES ../model/bus.jpg)` 引用——新克隆的仓库会因此装不上。已用 `!` 例外规则修复并入库。
- **相机只有 15fps**：sensor 跑的是 3264×2448@15 全分辨率模式，不是应用限制。
- **RGA 净收益只有 8ms**：转色省 14ms，但 detect_draw 反向慢 5ms，且 FPS 受相机限制不变。
- **重开设备救不了断流**：`rkisp_stream_stop` 超时后视频节点已卡死，需要重启板子。
- **README 死链**：指向不存在的 `docs/model-zoo-yolov8/README.md`，已删除。
- **浏览器复用旧 MJPEG 响应**：重新打开 `/stream.mjpg` 时 Chrome 可能复用缓存的旧流而不发新请求，看起来像没有画面，勾选 DevTools 的“禁用缓存”才能恢复。页面现在每次连接都加 `?t=时间戳`，服务端仍然只按问号前的路径路由。

## 10. 待办

- [ ] sensor 切 720p@30 模式（需要驱动/设备树支持），再评估帧率
- [ ] 把 `detect_draw` 拆成 letterbox / 推理 / 后处理 / 画框四段计时
- [ ] letterbox 用 RGA `imresize` 替换
- [ ] MJPEG 服务多客户端（当前单线程 `accept`，一个连接占满服务）
- [ ] 断流自愈：连续超时后尝试复位 ISP/CIF，而不是只重开视频节点
- [ ] 采集错误路径归还缓冲（`buffer.index` 越界时不 `QBUF`）
