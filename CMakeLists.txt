cmake_minimum_required(VERSION 3.20)

file(REAL_PATH "${CMAKE_SOURCE_DIR}" _inq_src_real)
file(REAL_PATH "${CMAKE_BINARY_DIR}" _inq_bin_real)
cmake_path(IS_PREFIX _inq_src_real "${_inq_bin_real}" NORMALIZE _inq_in_tree)
if(_inq_in_tree)
    message(FATAL_ERROR "Build directory must be outside the source tree (for example, /srv/storage/tmp/inquisitor-build); in-tree builds fail the clean-room gate.")
endif()

project(inquisitorport VERSION 0.1.0 LANGUAGES C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

option(INQ_SANITIZE "ASan+UBSan" OFF)
if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
    add_compile_options(-Wall -Wextra -Wpedantic)
    if(INQ_SANITIZE)
        add_compile_options(-fsanitize=address,undefined -fno-omit-frame-pointer)
        add_link_options(-fsanitize=address,undefined)
    endif()
endif()

option(INQ_STATIC_LINK "Link target dependencies statically" OFF)
if(INQ_SANITIZE AND INQ_STATIC_LINK)
    message(FATAL_ERROR "INQ_SANITIZE and INQ_STATIC_LINK cannot be combined")
endif()
find_package(PkgConfig REQUIRED)
if(INQ_STATIC_LINK)
    pkg_check_modules(SDL2 REQUIRED sdl2)
    if(NOT SDL2_STATIC_LDFLAGS)
        message(FATAL_ERROR "INQ_STATIC_LINK=ON requires static pkg-config metadata for sdl2")
    endif()
    set(_sdl2_archive "")
    foreach(_dir IN LISTS SDL2_STATIC_LIBRARY_DIRS)
        if(EXISTS "${_dir}/libSDL2.a")
            set(_sdl2_archive "${_dir}/libSDL2.a")
            break()
        endif()
    endforeach()
    if(NOT _sdl2_archive)
        find_library(INQ_SDL2_STATIC_ARCHIVE NAMES libSDL2.a HINTS ${SDL2_STATIC_LIBRARY_DIRS})
        if(INQ_SDL2_STATIC_ARCHIVE)
            set(_sdl2_archive "${INQ_SDL2_STATIC_ARCHIVE}")
        endif()
    endif()
    if(NOT _sdl2_archive)
        message(FATAL_ERROR "INQ_STATIC_LINK=ON requires libSDL2.a in library search paths (${SDL2_STATIC_LIBRARY_DIRS})")
    endif()
    set(_sdl2_static_deps "${SDL2_STATIC_LDFLAGS}")
    list(FILTER _sdl2_static_deps EXCLUDE REGEX "^-lSDL2$")
    add_library(inq_sdl2 INTERFACE)
    target_include_directories(inq_sdl2 INTERFACE ${SDL2_STATIC_INCLUDE_DIRS})
    target_compile_options(inq_sdl2 INTERFACE ${SDL2_STATIC_CFLAGS_OTHER})
    target_link_directories(inq_sdl2 INTERFACE ${SDL2_STATIC_LIBRARY_DIRS})
    if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
        target_link_options(inq_sdl2 INTERFACE -static)
    endif()
    target_link_libraries(inq_sdl2 INTERFACE "${_sdl2_archive}" ${_sdl2_static_deps})
else()
    pkg_check_modules(SDL2 REQUIRED IMPORTED_TARGET sdl2)
    add_library(inq_sdl2 ALIAS PkgConfig::SDL2)
endif()

set(INQ_COMPONENTS core platform input vfs fmt text sim ai render ui audio video endgame)
foreach(comp IN LISTS INQ_COMPONENTS)
    add_library(inq_${comp} STATIC src/${comp}/${comp}.c)
    target_include_directories(inq_${comp} PUBLIC src)
endforeach()

target_sources(inq_core PRIVATE src/core/lru.c)
target_link_libraries(inq_platform PUBLIC inq_sdl2 inq_core)
target_link_libraries(inq_input PUBLIC inq_core m PRIVATE inq_sdl2)
target_link_libraries(inq_vfs PUBLIC inq_core)
target_sources(inq_fmt PRIVATE
    src/fmt/fmt_tga.c
    src/fmt/fmt_bmp_cache.c
    src/fmt/fmt_bfi.c
    src/fmt/fmt_fpf.c
    src/fmt/fmt_ani.c
    src/fmt/fmt_lgfx.c
    src/fmt/fmt_map.c
    src/fmt/fmt_mps.c
    src/fmt/fmt_textxml.c
    src/fmt/fmt_dlg.c
    src/fmt/fmt_itm.c
    src/fmt/fmt_lp2.c
    src/fmt/fmt_chr.c
    src/fmt/fmt_pro.c
    src/fmt/fmt_xml2.c
)
target_link_libraries(inq_fmt PUBLIC inq_core m)
target_link_libraries(inq_text PUBLIC inq_vfs inq_fmt inq_core)
target_link_libraries(inq_ai PUBLIC inq_fmt inq_core m)
target_link_libraries(inq_sim PUBLIC inq_ai inq_fmt inq_vfs inq_text inq_input inq_core m)
target_link_libraries(inq_endgame PUBLIC inq_sim inq_fmt inq_core m)
target_link_libraries(inq_render PUBLIC inq_fmt inq_vfs inq_core m PRIVATE inq_sdl2)
target_link_libraries(inq_ui PUBLIC inq_sim inq_endgame inq_text inq_render inq_core m)
target_sources(inq_sim PRIVATE src/sim/world.c src/sim/world_combat.c src/sim/world_save_io.c)
target_sources(inq_ui PRIVATE src/ui/world_render.c)
target_link_libraries(inq_audio PUBLIC inq_vfs inq_fmt inq_core m PRIVATE inq_sdl2)
target_link_libraries(inq_video PUBLIC inq_vfs inq_fmt inq_core m)

add_executable(inquisitorport src/main.c)
target_link_libraries(inquisitorport PRIVATE
    inq_core inq_platform inq_input inq_vfs inq_fmt inq_text inq_sim
    inq_ai inq_render inq_ui inq_audio inq_video inq_endgame m
)

add_executable(drpkdump tools/drpkdump.c)
target_include_directories(drpkdump PRIVATE src)
target_link_libraries(drpkdump PRIVATE inq_vfs inq_core)
if(INQ_STATIC_LINK AND CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
    target_link_options(drpkdump PRIVATE -static)
endif()

add_executable(fmt3dump tools/fmt3dump.c)
target_include_directories(fmt3dump PRIVATE src)
target_link_libraries(fmt3dump PRIVATE inq_fmt inq_vfs inq_core)
if(INQ_STATIC_LINK AND CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
    target_link_options(fmt3dump PRIVATE -static)
endif()

add_executable(fmt2dump tools/fmt2dump.c)
target_include_directories(fmt2dump PRIVATE src)
target_link_libraries(fmt2dump PRIVATE inq_fmt inq_vfs inq_core m)
if(INQ_STATIC_LINK AND CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
    target_link_options(fmt2dump PRIVATE -static)
endif()

add_executable(fmt6dump tools/fmt6dump.c)
target_include_directories(fmt6dump PRIVATE src)
target_link_libraries(fmt6dump PRIVATE inq_fmt inq_vfs inq_core m)
if(INQ_STATIC_LINK AND CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
    target_link_options(fmt6dump PRIVATE -static)
endif()

add_executable(fmt5dump tools/fmt5dump.c)
target_include_directories(fmt5dump PRIVATE src)
target_link_libraries(fmt5dump PRIVATE inq_fmt inq_vfs inq_core m)
if(INQ_STATIC_LINK AND CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
    target_link_options(fmt5dump PRIVATE -static)
endif()

if(NOT CMAKE_CROSSCOMPILING)
    add_executable(check_clean_tool tools/check_clean.c)
    set_target_properties(check_clean_tool PROPERTIES
        C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF
    )
endif()

enable_testing()
add_subdirectory(tests)

if(NOT CMAKE_CROSSCOMPILING)
    add_custom_target(check-clean
        COMMAND $<TARGET_FILE:check_clean_tool> "${CMAKE_SOURCE_DIR}"
        VERBATIM
    )
else()
    add_custom_target(check-clean
        COMMAND /bin/sh "${CMAKE_SOURCE_DIR}/tools/check-clean.sh" --allow-self-check "${CMAKE_SOURCE_DIR}"
        VERBATIM
    )
endif()
