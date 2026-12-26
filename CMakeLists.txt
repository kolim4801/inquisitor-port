cmake_minimum_required(VERSION 3.20)

file(REAL_PATH "${CMAKE_SOURCE_DIR}" _inq_src_real)
file(REAL_PATH "${CMAKE_BINARY_DIR}" _inq_bin_real)
cmake_path(IS_PREFIX _inq_src_real "${_inq_bin_real}" NORMALIZE _inq_in_tree)
if(_inq_in_tree)
    message(FATAL_ERROR "Build directory must be outside the source tree (for example, /srv/storage/tmp/inquisitor-build); in-tree builds fail the clean-room gate.")
endif()

project(inquisitorport VERSION 1.0.0 LANGUAGES C)

include(GNUInstallDirs)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE "RelWithDebInfo" CACHE STRING "Build type" FORCE)
endif()

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

option(INQ_SANITIZE "ASan+UBSan" OFF)
option(INQ_LTO "Enable link-time optimization" OFF)
if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
    add_compile_options(-Wall -Wextra -Wpedantic)
    if(INQ_SANITIZE)
        add_compile_options(-fsanitize=address,undefined -fno-omit-frame-pointer)
        add_link_options(-fsanitize=address,undefined)
    else()
        add_compile_options(-ffunction-sections -fdata-sections -fno-math-errno -fno-trapping-math)
        if(APPLE)
            add_link_options(-Wl,-dead_strip)
        else()
            add_link_options(-Wl,--gc-sections)
        endif()
        if(INQ_LTO)
            set(CMAKE_INTERPROCEDURAL_OPTIMIZATION ON)
        endif()
    endif()
endif()

option(INQ_STATIC_LINK "Link target dependencies statically" OFF)
if(INQ_SANITIZE AND INQ_STATIC_LINK)
    message(FATAL_ERROR "INQ_SANITIZE and INQ_STATIC_LINK cannot be combined")
endif()
find_package(PkgConfig REQUIRED)
find_package(Threads REQUIRED)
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

if(INQ_STATIC_LINK)
    unset(_inq_vorbisfile_a CACHE)
    unset(_inq_vorbis_a CACHE)
    unset(_inq_ogg_a CACHE)
    unset(INQ_STATIC_VORBISFILE_LINKS CACHE)
    pkg_check_modules(VORBISFILE vorbisfile)
    if(VORBISFILE_FOUND AND VORBISFILE_STATIC_LDFLAGS)
        find_library(_inq_vorbisfile_a NAMES libvorbisfile.a HINTS ${VORBISFILE_STATIC_LIBRARY_DIRS})
        find_library(_inq_vorbis_a NAMES libvorbis.a HINTS ${VORBISFILE_STATIC_LIBRARY_DIRS})
        find_library(_inq_ogg_a NAMES libogg.a HINTS ${VORBISFILE_STATIC_LIBRARY_DIRS})
        if(_inq_vorbisfile_a AND _inq_vorbis_a AND _inq_ogg_a
           AND EXISTS "${_inq_vorbisfile_a}" AND EXISTS "${_inq_vorbis_a}" AND EXISTS "${_inq_ogg_a}")
            set(_vorbis_static_deps "${VORBISFILE_STATIC_LDFLAGS}")
            list(FILTER _vorbis_static_deps EXCLUDE REGEX "^-l(vorbisfile|vorbis|ogg)$")
            include(CMakePushCheckState)
            include(CheckCSourceCompiles)
            cmake_push_check_state(RESET)
            string(JOIN " " _vorbis_static_cflags ${VORBISFILE_STATIC_CFLAGS_OTHER})
            set(CMAKE_REQUIRED_FLAGS "${_vorbis_static_cflags}")
            set(CMAKE_REQUIRED_INCLUDES ${VORBISFILE_STATIC_INCLUDE_DIRS})
            set(CMAKE_REQUIRED_LIBRARIES
                "${_inq_vorbisfile_a}" "${_inq_vorbis_a}" "${_inq_ogg_a}" ${_vorbis_static_deps})
            if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
                set(CMAKE_REQUIRED_LINK_OPTIONS -static)
            endif()
            foreach(_dir IN LISTS VORBISFILE_STATIC_LIBRARY_DIRS)
                list(APPEND CMAKE_REQUIRED_LINK_OPTIONS "-L${_dir}")
            endforeach()
            set(_inq_had_try_compile_type FALSE)
            if(DEFINED CMAKE_TRY_COMPILE_TARGET_TYPE)
                set(_inq_had_try_compile_type TRUE)
                set(_inq_saved_try_compile_type "${CMAKE_TRY_COMPILE_TARGET_TYPE}")
            endif()
            set(CMAKE_TRY_COMPILE_TARGET_TYPE EXECUTABLE)
            check_c_source_compiles("#include <vorbis/vorbisfile.h>\nint main(int argc, char **argv) {\n    OggVorbis_File vf;\n    ov_callbacks cb = {0};\n    char buf[16];\n    int sec = 0;\n    volatile int run = (argc > 1);\n    if (run && ov_test_callbacks(argv, &vf, 0, 0, cb) == 0) {\n        (void)ov_info(&vf, 0);\n        if (ov_test_open(&vf) == 0) {\n            (void)ov_streams(&vf);\n            (void)ov_read(&vf, buf, (int)sizeof buf, 0, 2, 1, &sec);\n            (void)ov_pcm_seek(&vf, 0);\n            (void)ov_raw_seek(&vf, 0);\n        }\n        ov_clear(&vf);\n    }\n    return 0;\n}\n" INQ_STATIC_VORBISFILE_LINKS)
            if(_inq_had_try_compile_type)
                set(CMAKE_TRY_COMPILE_TARGET_TYPE "${_inq_saved_try_compile_type}")
            else()
                unset(CMAKE_TRY_COMPILE_TARGET_TYPE)
            endif()
            cmake_pop_check_state()

            if(INQ_STATIC_VORBISFILE_LINKS)
                add_library(inq_vorbisfile INTERFACE)
                target_include_directories(inq_vorbisfile INTERFACE ${VORBISFILE_STATIC_INCLUDE_DIRS})
                target_compile_options(inq_vorbisfile INTERFACE ${VORBISFILE_STATIC_CFLAGS_OTHER})
                target_link_directories(inq_vorbisfile INTERFACE ${VORBISFILE_STATIC_LIBRARY_DIRS})
                target_link_libraries(inq_vorbisfile INTERFACE
                    "${_inq_vorbisfile_a}" "${_inq_vorbis_a}" "${_inq_ogg_a}" ${_vorbis_static_deps})
            endif()
        endif()
    endif()
else()
    pkg_check_modules(VORBISFILE IMPORTED_TARGET vorbisfile)
    if(VORBISFILE_FOUND)
        add_library(inq_vorbisfile ALIAS PkgConfig::VORBISFILE)
    endif()
endif()

if(NOT INQ_STATIC_LINK)
    pkg_check_modules(INQ_FFMPEG IMPORTED_TARGET
        libavformat>=59.27
        libavcodec>=59.37
        libswscale>=6.7
        libswresample>=4.7
        libavutil>=57.28
    )
endif()

set(INQ_COMPONENTS core platform input vfs fmt text sim ai render ui audio video endgame)
foreach(comp IN LISTS INQ_COMPONENTS)
    add_library(inq_${comp} STATIC src/${comp}/${comp}.c)
    target_include_directories(inq_${comp} PUBLIC src)
endforeach()

target_sources(inq_core PRIVATE src/core/lru.c)
target_link_libraries(inq_platform PUBLIC inq_sdl2 inq_core PRIVATE Threads::Threads)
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
target_sources(inq_text PRIVATE src/text/ui_strings.c)
target_link_libraries(inq_ai PUBLIC inq_fmt inq_core m)
target_link_libraries(inq_sim PUBLIC inq_ai inq_fmt inq_vfs inq_text inq_input inq_core m)
target_link_libraries(inq_endgame PUBLIC inq_sim inq_fmt inq_core m)
target_link_libraries(inq_render PUBLIC inq_fmt inq_vfs inq_core m PRIVATE inq_sdl2 Threads::Threads)
target_sources(inq_render PRIVATE src/render/display_layout.c src/render/xbr_cpu.c src/render/xbr_gl.c src/render/gl_present.c src/render/gl_scene.c src/render/band_pool.c)
target_link_libraries(inq_ui PUBLIC inq_sim inq_endgame inq_text inq_render inq_video inq_core m
                              PRIVATE Threads::Threads)
target_sources(inq_sim PRIVATE src/sim/world.c src/sim/world_combat.c src/sim/world_magic.c src/sim/world_save_io.c src/sim/classic_save.c)
target_sources(inq_ui PRIVATE src/ui/world_render.c src/ui/hud_qol.c src/ui/eternal_hub.c src/ui/frontend.c src/ui/frontend_render.c src/ui/side_borders.c)
target_sources(inq_audio PRIVATE src/audio/audio_decode.c src/audio/audio_ambient.c)
target_link_libraries(inq_audio PUBLIC inq_vfs inq_fmt inq_core m PRIVATE inq_sdl2)
if(TARGET inq_vorbisfile)
    target_link_libraries(inq_audio PRIVATE inq_vorbisfile)
    target_compile_definitions(inq_audio PUBLIC INQ_HAVE_VORBISFILE=1)
else()
    target_compile_definitions(inq_audio PUBLIC INQ_HAVE_VORBISFILE=0)
endif()
target_link_libraries(inq_video PUBLIC inq_vfs inq_fmt inq_core m)
if(TARGET PkgConfig::INQ_FFMPEG)
    target_link_libraries(inq_video PRIVATE PkgConfig::INQ_FFMPEG)
    target_compile_definitions(inq_video PUBLIC INQ_HAVE_FFMPEG=1)
else()
    target_compile_definitions(inq_video PUBLIC INQ_HAVE_FFMPEG=0)
endif()

add_executable(inquisitorport src/main.c)
install(TARGETS inquisitorport RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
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
