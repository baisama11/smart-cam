cmake_minimum_required(VERSION 3.16)
project(yolov8_camera LANGUAGES C CXX)

if (NOT CMAKE_SYSTEM_NAME STREQUAL "Linux" OR
    NOT CMAKE_SYSTEM_PROCESSOR MATCHES "^(aarch64|arm64)$")
    message(FATAL_ERROR "This project targets RK3576 Linux AArch64. Run build-linux.sh from WSL or the board.")
endif()

set(PROJECT_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../..")
set(UTILS "${PROJECT_ROOT}/utils")
add_subdirectory("${PROJECT_ROOT}/3rdparty" third_party)
find_package(Threads REQUIRED)

# 网页修改后重新生成内嵌页面，开发板无需单独部署 HTML。
set(WEB_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../web")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
    "${WEB_DIR}/preview.html"
    "${WEB_DIR}/events.html"
)
file(READ "${WEB_DIR}/preview.html" PREVIEW_HTML)
file(READ "${WEB_DIR}/events.html" EVENTS_HTML)
configure_file(web_pages.h.in web_pages.h @ONLY)

add_executable(yolov8_camera
    main.cpp
    camera.cpp
    detection.cpp
    mjpeg_server.cpp
    video_pipeline.cpp
    preview/preview.cpp
    preview/preview_channel.cpp
    network/http.cpp
    network/tcp.cpp
    postprocess.cc
    rknpu2/yolov8.cc
    "${UTILS}/file_utils.c"
    "${UTILS}/image_drawing.c"
    "${UTILS}/image_utils.c"
)
target_compile_features(yolov8_camera PRIVATE cxx_std_11)
target_include_directories(yolov8_camera PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}"
    "${CMAKE_CURRENT_BINARY_DIR}"
    "${UTILS}"
    ${VENDOR_INCLUDES}
)
target_link_libraries(yolov8_camera PRIVATE
    ${VENDOR_LIBRARIES} Threads::Threads "${CMAKE_DL_LIBS}" m
)

option(ENABLE_RTSP "Build the optional GStreamer RTSP output" OFF)
if (ENABLE_RTSP)
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(GSTREAMER REQUIRED IMPORTED_TARGET
        gstreamer-1.0>=1.10 gstreamer-video-1.0 gstreamer-rtsp-server-1.0
    )
    target_sources(yolov8_camera PRIVATE rtsp_stream.cpp rtsp_server.cpp)
    target_compile_definitions(yolov8_camera PRIVATE ENABLE_RTSP)
    target_link_libraries(yolov8_camera PRIVATE PkgConfig::GSTREAMER)

    # 共享模式用 appsrc 的有界丢帧队列。老版本仍可运行独立的 --rtsp。
    pkg_check_modules(GSTREAMER_APP QUIET IMPORTED_TARGET gstreamer-app-1.0>=1.20)
    if (GSTREAMER_APP_FOUND)
        target_sources(yolov8_camera PRIVATE rtsp_output.cpp)
        target_compile_definitions(yolov8_camera PRIVATE ENABLE_SHARED_RTSP)
        target_link_libraries(yolov8_camera PRIVATE PkgConfig::GSTREAMER_APP)
    else()
        message(STATUS "RTSP only: shared capture requires gstreamer-app-1.0 >= 1.20")
    endif()
endif()

option(ENABLE_RECORDING "Build the GStreamer MP4 event recording mode" OFF)
if (ENABLE_RECORDING)
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(GSTREAMER_RECORDING REQUIRED IMPORTED_TARGET
        gstreamer-app-1.0>=1.20 gstreamer-video-1.0
    )
    target_sources(yolov8_camera PRIVATE event_recorder.cpp network/http_file.cpp)
    target_compile_definitions(yolov8_camera PRIVATE ENABLE_RECORDING)
    target_link_libraries(yolov8_camera PRIVATE PkgConfig::GSTREAMER_RECORDING)
endif()

set_target_properties(yolov8_camera PROPERTIES INSTALL_RPATH "$ORIGIN/lib")
install(TARGETS yolov8_camera RUNTIME DESTINATION .)
install(FILES
    ../model/yolov8.rknn
    ../model/coco_80_labels_list.txt
    ../model/bus.jpg
    DESTINATION model
)
