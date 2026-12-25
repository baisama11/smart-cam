#!/usr/bin/env bash
# 不改开发板，在本机编译并运行主机测试，再检查 C++ 代码格式。
# 用法：在 rk3576-yolov8-camera/ 下运行 `bash scripts/check-host.sh`。
# 不验证交叉编译、板端采集、RKNN 推理和 RTSP 播放。
set -euo pipefail

root="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$root"

cxx="${CXX:-g++}"
out="${HOST_CHECK_BUILD_DIR:-$root/build/host-tests}"

if ! command -v "$cxx" >/dev/null 2>&1; then
    echo "找不到 C++ 编译器：$cxx" >&2
    exit 1
fi

if ! command -v pkg-config >/dev/null 2>&1 || ! pkg-config --exists gstreamer-1.0; then
    echo "缺少 GStreamer 核心开发库，无法编译 gst_pipeline_check_test。请先安装 libgstreamer1.0-dev（或所在发行版对应的开发包）。" >&2
    exit 1
fi

mkdir -p "$out"

common=(-std=c++11 -Wall -Wextra -Werror -I"$root/app/yolov8_camera/cpp")
mapfile -t gst_flags < <(pkg-config --cflags --libs gstreamer-1.0 | tr ' ' '\n')

echo "[1/7] preview_channel_test"
"$cxx" "${common[@]}" -pthread \
    app/yolov8_camera/tests/preview_channel_test.cpp \
    app/yolov8_camera/cpp/preview/preview_channel.cpp \
    -o "$out/preview_channel_test"
timeout 60s "$out/preview_channel_test"

echo "[2/7] gst_pipeline_check_test"
"$cxx" "${common[@]}" \
    app/yolov8_camera/tests/gst_pipeline_check_test.cpp \
    "${gst_flags[@]}" \
    -o "$out/gst_pipeline_check_test"
timeout 60s "$out/gst_pipeline_check_test"

echo "[3/7] http_test"
"$cxx" "${common[@]}" -DENABLE_RECORDING \
    app/yolov8_camera/tests/http_test.cpp \
    app/yolov8_camera/cpp/network/http.cpp \
    app/yolov8_camera/cpp/network/http_file.cpp \
    -o "$out/http_test"
timeout 60s "$out/http_test"

echo "[4/7] tcp_test"
"$cxx" "${common[@]}" -pthread \
    app/yolov8_camera/tests/tcp_test.cpp \
    app/yolov8_camera/cpp/network/tcp.cpp \
    -o "$out/tcp_test"
timeout 8s "$out/tcp_test"

echo "[5/7] rgb_buffer_test"
"$cxx" "${common[@]}" app/yolov8_camera/tests/rgb_buffer_test.cpp -o "$out/rgb_buffer_test"
timeout 60s "$out/rgb_buffer_test"

echo "[6/7] video_pipeline_test"
gst_modules=('gstreamer-app-1.0 >= 1.20' gstreamer-video-1.0)
if ! pkg-config --exists "${gst_modules[@]}"; then
    echo "录像回归需要 GStreamer App 1.20+ 和 Video 开发库，安装说明见工程 README。" >&2
    exit 1
fi
mapfile -t video_flags < <(pkg-config --cflags --libs "${gst_modules[@]}" | tr ' ' '\n')
"$cxx" "${common[@]}" -DENABLE_RECORDING -pthread \
    -Iutils -isystem 3rdparty/rknpu2/include -isystem 3rdparty/librga/include \
    -isystem 3rdparty/jpeg_turbo/include \
    app/yolov8_camera/tests/video_pipeline_test.cpp \
    app/yolov8_camera/cpp/video_pipeline.cpp \
    app/yolov8_camera/cpp/event_recorder.cpp \
    "${video_flags[@]}" -o "$out/video_pipeline_test"
clip_dir=$(mktemp -d "$out/clips.XXXXXXXX")
trap 'rm -f -- "$clip_dir"/*.mp4 "$clip_dir"/*.mp4.part; rmdir -- "$clip_dir"' EXIT
timeout 40s "$out/video_pipeline_test" "$clip_dir"
if compgen -G "$clip_dir/*.mp4.part" >/dev/null; then
    echo "录像结束后仍有临时文件。" >&2
    exit 1
fi

echo "[7/7] clang-format"
format_bin="${CLANG_FORMAT:-clang-format}"
if ! command -v "$format_bin" >/dev/null 2>&1; then
    echo "找不到 $format_bin，无法检查 C++ 格式。" >&2
    exit 1
fi

# 同时检查尚未 git add 的新源码，跳过被忽略的产物。
mapfile -d '' -t format_files < <(
    git ls-files -z --cached --others --exclude-standard -- \
        'app/yolov8_camera/*.cpp' 'app/yolov8_camera/*.cc' \
        'app/yolov8_camera/*.h' 'app/yolov8_camera/*.hpp'
)

if ((${#format_files[@]} == 0)); then
    echo "没有找到可检查的 C++ 源文件。" >&2
    exit 1
fi

"$format_bin" \
    --style="file:$root/app/yolov8_camera/cpp/.clang-format" \
    --dry-run --Werror \
    "${format_files[@]}"

echo "全部主机检查通过。这不等于交叉编译或板端验证。"
