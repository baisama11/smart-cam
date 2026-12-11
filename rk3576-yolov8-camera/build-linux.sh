#!/usr/bin/env bash
set -euo pipefail

usage() {
    echo "Usage: bash build-linux.sh [-t rk3576] [-a aarch64] [-d yolov8_camera]"
}

target=rk3576
arch=aarch64
app=yolov8_camera
while getopts 't:a:d:h' option; do
    case "$option" in
        t) target=$OPTARG ;;
        a) arch=$OPTARG ;;
        d) app=$OPTARG ;;
        h) usage; exit 0 ;;
        *) usage >&2; exit 2 ;;
    esac
done
shift "$((OPTIND - 1))"
if [[ $# -ne 0 || $target != rk3576 || $arch != aarch64 || $app != yolov8_camera ]]; then
    usage >&2
    exit 2
fi

root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
platform="${target}_linux_${arch}"
rtsp=${ENABLE_RTSP:-OFF}
recording=${ENABLE_RECORDING:-OFF}
build_dir="$root/build/${platform}/${app}-${rtsp}"
if [[ $recording == ON ]]; then
    build_dir+="-recording"
fi
install_dir="$root/install/${platform}/${app}"
args=(-DCMAKE_BUILD_TYPE=Release "-DENABLE_RTSP=$rtsp" "-DENABLE_RECORDING=$recording")
if [[ $(uname -m) != "$arch" || -n ${RK3576_SYSROOT:-} ]]; then
    args+=("-DCMAKE_TOOLCHAIN_FILE=$root/cmake/rk3576-linux-aarch64.cmake")
    if [[ ( $rtsp == ON || $recording == ON ) && -z ${RK3576_SYSROOT:-} ]]; then
        echo 'Cross-compiling RTSP or recording requires RK3576_SYSROOT with the target GStreamer development libraries.' >&2
        exit 2
    fi
    args+=("-DRK3576_SYSROOT=${RK3576_SYSROOT:-}")
fi

cmake -S "$root/app/$app/cpp" -B "$build_dir" "${args[@]}"
cmake --build "$build_dir" --parallel "${BUILD_JOBS:-4}"
cmake --install "$build_dir" --prefix "$install_dir"
printf '\nPackage: %s\n' "$install_dir"
