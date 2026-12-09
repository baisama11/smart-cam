set(VENDOR_ROOT "${CMAKE_CURRENT_SOURCE_DIR}")
set(RKNN_RUNTIME "${VENDOR_ROOT}/rknpu2/Linux/aarch64/librknnrt.so")
set(VENDOR_INCLUDES
    "${VENDOR_ROOT}/rknpu2/include"
    "${VENDOR_ROOT}/librga/include"
    "${VENDOR_ROOT}/jpeg_turbo/include"
    "${VENDOR_ROOT}/stb_image"
    PARENT_SCOPE
)
set(VENDOR_LIBRARIES
    "${RKNN_RUNTIME}"
    "${VENDOR_ROOT}/librga/Linux/aarch64/librga.a"
    "${VENDOR_ROOT}/jpeg_turbo/Linux/aarch64/libturbojpeg.a"
    PARENT_SCOPE
)
install(FILES "${RKNN_RUNTIME}" DESTINATION lib)
