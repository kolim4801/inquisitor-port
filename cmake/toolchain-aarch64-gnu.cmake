set(CMAKE_SYSTEM_NAME Linux)
set(CMAKE_SYSTEM_PROCESSOR aarch64)
set(CMAKE_C_COMPILER "aarch64-linux-gnu-gcc")
set(INQ_STATIC_LINK OFF CACHE BOOL "Link target dependencies statically")

if(NOT CMAKE_SYSROOT)
    message(FATAL_ERROR "Set -DCMAKE_SYSROOT=/path/to/aarch64-linux-gnu-sysroot when using cmake/toolchain-aarch64-gnu.cmake.")
endif()
if(NOT IS_ABSOLUTE "${CMAKE_SYSROOT}")
    message(FATAL_ERROR "CMAKE_SYSROOT '${CMAKE_SYSROOT}' must be an absolute path.")
endif()
if(NOT IS_DIRECTORY "${CMAKE_SYSROOT}")
    message(FATAL_ERROR "CMAKE_SYSROOT '${CMAKE_SYSROOT}' is not an existing directory.")
endif()

option(INQ_TUNE_A35 "Tune for Cortex-A35" ON)
if(INQ_TUNE_A35 AND NOT CMAKE_C_FLAGS_INIT MATCHES "(^| )-mcpu=cortex-a35( |$)")
    string(APPEND CMAKE_C_FLAGS_INIT " -mcpu=cortex-a35")
endif()

list(APPEND CMAKE_TRY_COMPILE_PLATFORM_VARIABLES INQ_TUNE_A35 PKG_CONFIG_EXECUTABLE)

list(APPEND CMAKE_FIND_ROOT_PATH "${CMAKE_SYSROOT}")
list(REMOVE_DUPLICATES CMAKE_FIND_ROOT_PATH)

set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)

find_program(PKG_CONFIG_EXECUTABLE NAMES aarch64-linux-gnu-pkg-config pkg-config)
if(NOT PKG_CONFIG_EXECUTABLE)
    message(FATAL_ERROR "pkg-config not found; install pkg-config-aarch64-linux-gnu or pkg-config")
endif()
set(PKG_CONFIG_USE_CMAKE_PREFIX_PATH FALSE CACHE BOOL "Disable host CMAKE_PREFIX_PATH for cross pkg-config" FORCE)

set(_inq_pc_dirs "")
set(_inq_pc_candidates
    "${CMAKE_SYSROOT}/usr/lib/aarch64-linux-gnu/pkgconfig"
    "${CMAKE_SYSROOT}/usr/lib64/pkgconfig"
    "${CMAKE_SYSROOT}/usr/lib/pkgconfig"
    "${CMAKE_SYSROOT}/usr/local/lib/aarch64-linux-gnu/pkgconfig"
    "${CMAKE_SYSROOT}/usr/local/lib64/pkgconfig"
    "${CMAKE_SYSROOT}/usr/local/lib/pkgconfig"
    "${CMAKE_SYSROOT}/lib/aarch64-linux-gnu/pkgconfig"
    "${CMAKE_SYSROOT}/lib64/pkgconfig"
    "${CMAKE_SYSROOT}/lib/pkgconfig"
    "${CMAKE_SYSROOT}/usr/share/pkgconfig"
    "${CMAKE_SYSROOT}/usr/local/share/pkgconfig")
foreach(_inq_pc_dir IN LISTS _inq_pc_candidates)
    if(IS_DIRECTORY "${_inq_pc_dir}")
        list(APPEND _inq_pc_dirs "${_inq_pc_dir}")
    endif()
endforeach()
list(REMOVE_DUPLICATES _inq_pc_dirs)
string(JOIN ":" _inq_pc_libdir ${_inq_pc_dirs})
if("${_inq_pc_libdir}" STREQUAL "")
    message(FATAL_ERROR "No target pkg-config directories found; populate pkgconfig metadata under the target root.")
endif()
set(ENV{PKG_CONFIG_PATH} "")
set(ENV{PKG_CONFIG_LIBDIR} "${_inq_pc_libdir}")
set(ENV{PKG_CONFIG_SYSROOT_DIR} "${CMAKE_SYSROOT}")
unset(_inq_pc_candidates)
unset(_inq_pc_dir)
unset(_inq_pc_dirs)
unset(_inq_pc_libdir)

if(NOT DEFINED CMAKE_CROSSCOMPILING_EMULATOR)
    find_program(INQ_QEMU_AARCH64 NAMES qemu-aarch64-static qemu-aarch64)
    if(INQ_QEMU_AARCH64)
        set(CMAKE_CROSSCOMPILING_EMULATOR "${INQ_QEMU_AARCH64}" "-L" "${CMAKE_SYSROOT}")
    endif()
endif()
