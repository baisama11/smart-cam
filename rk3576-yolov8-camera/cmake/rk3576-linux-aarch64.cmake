set(CMAKE_SYSTEM_NAME Linux)
set(CMAKE_SYSTEM_PROCESSOR aarch64)
set(CMAKE_C_COMPILER aarch64-linux-gnu-gcc)
set(CMAKE_CXX_COMPILER aarch64-linux-gnu-g++)

set(RK3576_SYSROOT "" CACHE PATH "Path to the RK3576 target development sysroot")
list(APPEND CMAKE_TRY_COMPILE_PLATFORM_VARIABLES RK3576_SYSROOT)
if (NOT RK3576_SYSROOT)
    return()
endif()
if (NOT IS_ABSOLUTE "${RK3576_SYSROOT}" OR NOT IS_DIRECTORY "${RK3576_SYSROOT}/usr/include")
    message(FATAL_ERROR "Set -DRK3576_SYSROOT to the absolute path of the board sysroot containing usr/include.")
endif()
set(CMAKE_SYSROOT "${RK3576_SYSROOT}")

set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)

# Run WSL's pkg-config against the board's GStreamer and GLib metadata.
set(PKG_CONFIG_USE_CMAKE_PREFIX_PATH FALSE)
set(ENV{PKG_CONFIG_PATH} "")
set(ENV{PKG_CONFIG_SYSROOT_DIR} "${CMAKE_SYSROOT}")
set(ENV{PKG_CONFIG_LIBDIR} "${CMAKE_SYSROOT}/usr/lib/aarch64-linux-gnu/pkgconfig:${CMAKE_SYSROOT}/usr/lib/pkgconfig:${CMAKE_SYSROOT}/usr/share/pkgconfig")

# Locate the GStreamer libraries' own dependencies at link time.
set(CMAKE_EXE_LINKER_FLAGS_INIT
    "\"-Wl,-rpath-link,${CMAKE_SYSROOT}/lib/aarch64-linux-gnu\" \"-Wl,-rpath-link,${CMAKE_SYSROOT}/usr/lib/aarch64-linux-gnu\"")
