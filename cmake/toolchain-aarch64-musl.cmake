set(INQ_VIM1S_CROSS_ROOT "/srv/storage/tools/vim1s-cross" CACHE PATH "VIM1S cross-toolchain root")

set(CMAKE_SYSTEM_NAME Linux)
set(CMAKE_SYSTEM_PROCESSOR aarch64)
set(CMAKE_C_COMPILER "${INQ_VIM1S_CROSS_ROOT}/aarch64-linux-musl-cross/bin/aarch64-linux-musl-gcc")
set(INQ_STATIC_LINK ON CACHE BOOL "Link target dependencies statically")

option(INQ_TUNE_A35 "Tune for Cortex-A35" ON)
if(INQ_TUNE_A35)
    if(NOT CMAKE_C_FLAGS_INIT MATCHES "(^| )-mcpu=cortex-a35( |$)")
        string(APPEND CMAKE_C_FLAGS_INIT " -mcpu=cortex-a35")
    endif()
endif()

set(CMAKE_FIND_ROOT_PATH
    "${INQ_VIM1S_CROSS_ROOT}/aarch64-linux-musl-cross/aarch64-linux-musl"
    "${INQ_VIM1S_CROSS_ROOT}/sdl2-musl"
)
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)
set(PKG_CONFIG_USE_CMAKE_PREFIX_PATH FALSE CACHE BOOL "Disable host CMAKE_PREFIX_PATH for cross pkg-config" FORCE)
set(ENV{PKG_CONFIG_PATH} "")
set(ENV{PKG_CONFIG_LIBDIR} "${INQ_VIM1S_CROSS_ROOT}/sdl2-musl/lib/pkgconfig")
set(ENV{PKG_CONFIG_SYSROOT_DIR} "")

if(NOT DEFINED CMAKE_CROSSCOMPILING_EMULATOR)
    find_program(INQ_QEMU_AARCH64 NAMES qemu-aarch64-static qemu-aarch64)
    if(INQ_QEMU_AARCH64)
        set(CMAKE_CROSSCOMPILING_EMULATOR "${INQ_QEMU_AARCH64}")
    endif()
endif()
