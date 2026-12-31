add_executable(test_components test_components.c)
target_include_directories(test_components PRIVATE ${CMAKE_SOURCE_DIR}/src)
target_link_libraries(test_components PRIVATE inq_ui inq_endgame inq_sim inq_ai inq_audio inq_video inq_platform inq_render inq_text inq_fmt inq_vfs inq_input inq_core m)

add_executable(test_core test_core.c)
target_include_directories(test_core PRIVATE ${CMAKE_SOURCE_DIR}/src)
target_link_libraries(test_core PRIVATE inq_platform inq_core)

add_executable(test_sim test_sim.c)
target_include_directories(test_sim PRIVATE ${CMAKE_SOURCE_DIR}/src)
target_link_libraries(test_sim PRIVATE inq_sim inq_core m)
if(INQ_STATIC_LINK AND CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
    target_link_options(test_sim PRIVATE -static)
endif()

add_executable(test_save_io test_save_io.c)
target_include_directories(test_save_io PRIVATE ${CMAKE_SOURCE_DIR}/src)
target_link_libraries(test_save_io PRIVATE inq_sim inq_core m)
if(INQ_STATIC_LINK AND CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
    target_link_options(test_save_io PRIVATE -static)
endif()
add_executable(test_classic_save test_classic_save.c)
target_include_directories(test_classic_save PRIVATE ${CMAKE_SOURCE_DIR}/src)
target_link_libraries(test_classic_save PRIVATE inq_sim inq_vfs inq_core m)
if(INQ_STATIC_LINK AND CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
    target_link_options(test_classic_save PRIVATE -static)
endif()

add_executable(test_input test_input.c)
target_include_directories(test_input PRIVATE ${CMAKE_SOURCE_DIR}/src)
target_link_libraries(test_input PRIVATE inq_input inq_core inq_sdl2 m)

add_executable(test_render test_render.c)
target_include_directories(test_render PRIVATE ${CMAKE_SOURCE_DIR}/src)
target_link_libraries(test_render PRIVATE inq_ui inq_render inq_core inq_sdl2 m)

add_executable(test_audio test_audio.c)
target_include_directories(test_audio PRIVATE ${CMAKE_SOURCE_DIR}/src)
target_link_libraries(test_audio PRIVATE inq_audio inq_sim inq_vfs inq_fmt inq_core inq_sdl2 m)

add_executable(test_video test_video.c)
target_include_directories(test_video PRIVATE ${CMAKE_SOURCE_DIR}/src)
target_link_libraries(test_video PRIVATE inq_video inq_vfs inq_core m)
target_compile_definitions(test_video PRIVATE INQ_USE_FFMPEG=$<BOOL:${INQ_USE_FFMPEG}>)
if(INQ_STATIC_LINK AND CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
    target_link_options(test_video PRIVATE -static)
endif()

option(INQ_ENFORCE_PERF_TESTS "Register wall-clock and process RSS budget gate in CTest" OFF)

add_executable(test_budgets test_budgets.c)
target_include_directories(test_budgets PRIVATE ${CMAKE_SOURCE_DIR}/src)
target_link_libraries(test_budgets PRIVATE inq_render inq_text inq_sim inq_platform inq_core inq_sdl2 m)

add_executable(test_multiclass test_multiclass.c)
target_include_directories(test_multiclass PRIVATE ${CMAKE_SOURCE_DIR}/src)
target_link_libraries(test_multiclass PRIVATE inq_ui inq_sim inq_text inq_render inq_vfs inq_fmt inq_core inq_sdl2 m)

add_executable(test_frontend test_frontend.c)
target_include_directories(test_frontend PRIVATE ${CMAKE_SOURCE_DIR}/src)
target_link_libraries(test_frontend PRIVATE inq_ui inq_sim inq_text inq_render inq_vfs inq_fmt inq_input inq_core inq_sdl2 m)

add_executable(test_vfs test_vfs.c)
target_include_directories(test_vfs PRIVATE ${CMAKE_SOURCE_DIR}/src)
target_link_libraries(test_vfs PRIVATE inq_vfs inq_core)
if(INQ_STATIC_LINK AND CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
    target_link_options(test_vfs PRIVATE -static)
endif()

add_executable(test_fmt_img test_fmt_img.c)
target_include_directories(test_fmt_img PRIVATE ${CMAKE_SOURCE_DIR}/src)
target_link_libraries(test_fmt_img PRIVATE inq_fmt inq_core)
if(INQ_STATIC_LINK AND CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
    target_link_options(test_fmt_img PRIVATE -static)
endif()

add_executable(test_fmt2 test_fmt2.c)
target_include_directories(test_fmt2 PRIVATE ${CMAKE_SOURCE_DIR}/src)
target_link_libraries(test_fmt2 PRIVATE inq_fmt inq_core m)
if(INQ_STATIC_LINK AND CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
    target_link_options(test_fmt2 PRIVATE -static)
endif()

add_executable(test_fmt5_mps test_fmt5_mps.c)
target_include_directories(test_fmt5_mps PRIVATE ${CMAKE_SOURCE_DIR}/src)
target_link_libraries(test_fmt5_mps PRIVATE inq_fmt inq_core m)
if(INQ_STATIC_LINK AND CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
    target_link_options(test_fmt5_mps PRIVATE -static)
endif()

add_executable(test_fmt5_map test_fmt5_map.c)
target_include_directories(test_fmt5_map PRIVATE ${CMAKE_SOURCE_DIR}/src)
target_link_libraries(test_fmt5_map PRIVATE inq_fmt inq_core m)
if(INQ_STATIC_LINK AND CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
    target_link_options(test_fmt5_map PRIVATE -static)
endif()

add_executable(test_fmt6 test_fmt6.c)
target_include_directories(test_fmt6 PRIVATE ${CMAKE_SOURCE_DIR}/src)
target_link_libraries(test_fmt6 PRIVATE inq_fmt inq_core m)
if(INQ_STATIC_LINK AND CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
    target_link_options(test_fmt6 PRIVATE -static)
endif()

add_executable(test_dlg test_dlg.c)
target_include_directories(test_dlg PRIVATE ${CMAKE_SOURCE_DIR}/src)
target_link_libraries(test_dlg PRIVATE inq_fmt inq_vfs inq_core m)
if(INQ_STATIC_LINK AND CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
    target_link_options(test_dlg PRIVATE -static)
endif()

add_executable(test_itm test_itm.c)
target_include_directories(test_itm PRIVATE ${CMAKE_SOURCE_DIR}/src)
target_link_libraries(test_itm PRIVATE inq_fmt inq_vfs inq_core m)
if(INQ_STATIC_LINK AND CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
    target_link_options(test_itm PRIVATE -static)
endif()

add_executable(test_endgame test_endgame.c)
target_include_directories(test_endgame PRIVATE ${CMAKE_SOURCE_DIR}/src)
target_link_libraries(test_endgame PRIVATE inq_endgame inq_sim inq_core m)
if(INQ_STATIC_LINK AND CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
    target_link_options(test_endgame PRIVATE -static)
endif()

if(NOT CMAKE_CROSSCOMPILING OR CMAKE_CROSSCOMPILING_EMULATOR)
    if(TARGET inquisitor-setup-gui)
        add_executable(test_setup_gui test_setup_gui.c)
        target_include_directories(test_setup_gui PRIVATE ${CMAKE_SOURCE_DIR}/src)
        target_compile_definitions(test_setup_gui PRIVATE INQ_SETUP_VERSION="${PROJECT_VERSION}")
        target_link_libraries(test_setup_gui PRIVATE inq_core)
        add_test(NAME setup_gui COMMAND test_setup_gui $<TARGET_FILE:inquisitor-setup-gui>)
        set_tests_properties(setup_gui PROPERTIES ENVIRONMENT "SDL_VIDEODRIVER=dummy" SKIP_RETURN_CODE 77)
    endif()
    add_test(NAME components COMMAND test_components)
    add_test(NAME core COMMAND test_core)
    add_test(NAME sim COMMAND test_sim)
    add_test(NAME save_io_codec COMMAND test_save_io --codec-only)
    add_test(NAME save_io_disk COMMAND test_save_io --disk-only)
    set_tests_properties(save_io_disk PROPERTIES SKIP_RETURN_CODE 77)
    add_test(NAME classic_save COMMAND test_classic_save)
    add_test(NAME input COMMAND test_input)
    add_test(NAME render COMMAND test_render)
    add_test(NAME audio COMMAND test_audio --unit-only)
    set_tests_properties(audio PROPERTIES ENVIRONMENT "SDL_AUDIODRIVER=dummy;SDL_VIDEODRIVER=dummy")
    add_test(NAME audio_disk COMMAND test_audio --disk-only)
    set_tests_properties(audio_disk PROPERTIES
        ENVIRONMENT "SDL_AUDIODRIVER=dummy;SDL_VIDEODRIVER=dummy"
        SKIP_RETURN_CODE 77)
    add_test(NAME audio_mounted COMMAND test_audio --mounted-only)
    set_tests_properties(audio_mounted PROPERTIES
        ENVIRONMENT "SDL_AUDIODRIVER=dummy;SDL_VIDEODRIVER=dummy"
        SKIP_RETURN_CODE 77)
    add_test(NAME video COMMAND test_video)
    add_test(NAME budgets COMMAND test_budgets)
    add_test(NAME multiclass COMMAND test_multiclass --unit-only)
    add_test(NAME multiclass_mounted COMMAND test_multiclass --mounted-only)
    set_tests_properties(multiclass_mounted PROPERTIES SKIP_RETURN_CODE 77)
    add_test(NAME frontend COMMAND test_frontend --unit-only)
    add_test(NAME frontend_mounted COMMAND test_frontend --mounted-only)
    set_tests_properties(frontend_mounted PROPERTIES SKIP_RETURN_CODE 77)
    add_test(NAME vfs COMMAND test_vfs)
    add_test(NAME fmt_img COMMAND test_fmt_img)
    add_test(NAME fmt2 COMMAND test_fmt2)
    add_test(NAME fmt5_mps COMMAND test_fmt5_mps)
    add_test(NAME fmt5_map COMMAND test_fmt5_map)
    add_test(NAME fmt6 COMMAND test_fmt6)
    add_test(NAME dlg COMMAND test_dlg)
    add_test(NAME itm COMMAND test_itm)
    add_test(NAME endgame COMMAND test_endgame)
    if(INQ_ENFORCE_PERF_TESTS)
        add_test(NAME budgets_perf COMMAND test_budgets --enforce-budgets)
        set_tests_properties(budgets_perf PROPERTIES LABELS "perf")
    endif()
    set(_inq_emu "")
    if(CMAKE_CROSSCOMPILING)
        set(_inq_emu "${CMAKE_CROSSCOMPILING_EMULATOR}")
    endif()
    string(REPLACE "." "\\." _inq_version_regex "${PROJECT_VERSION}")
    add_test(NAME cli_version COMMAND ${CMAKE_COMMAND}
        -DEXPECTED_RC=0
        -DSTREAM=STDOUT
        "-DEXPECT_REGEX=^inquisitorport ${_inq_version_regex}$"
        -P ${CMAKE_SOURCE_DIR}/cmake/check_cli.cmake
        -- ${_inq_emu} $<TARGET_FILE:inquisitorport> --version)
    add_test(NAME cli_usage_error COMMAND ${CMAKE_COMMAND}
        -DEXPECTED_RC=2
        -DSTREAM=STDERR
        "-DEXPECT_REGEX=unknown argument"
        -P ${CMAKE_SOURCE_DIR}/cmake/check_cli.cmake
        -- ${_inq_emu} $<TARGET_FILE:inquisitorport> --bogus)
    add_test(NAME cli_ticks_smoke COMMAND ${CMAKE_COMMAND}
        -DEXPECTED_RC=0
        -DSTREAM=STDOUT
        "-DEXPECT_REGEX=^RESULT mode=ticks ticks=16 seed=0x000000000000002a digest=0x37c44f5c6959c6d6 res=800x600 lang=cz$"
        -P ${CMAKE_SOURCE_DIR}/cmake/check_cli.cmake
        -- ${_inq_emu} $<TARGET_FILE:inquisitorport> --ticks 16 --seed 42 --settings ${CMAKE_SOURCE_DIR}/tests/fixtures/settings.ini)
    add_test(NAME cli_lang_valid COMMAND ${CMAKE_COMMAND}
        -DEXPECTED_RC=0
        -DSTREAM=STDOUT
        "-DEXPECT_REGEX=^RESULT mode=ticks ticks=4 seed=0x000000000000002a digest=0x[0-9a-f]+ res=800x600 lang=cz$"
        -P ${CMAKE_SOURCE_DIR}/cmake/check_cli.cmake
        -- ${_inq_emu} $<TARGET_FILE:inquisitorport> --ticks 4 --seed 42 --lang cz)
    add_test(NAME cli_lang_invalid COMMAND ${CMAKE_COMMAND}
        -DEXPECTED_RC=2
        -DSTREAM=STDERR
        "-DEXPECT_REGEX=invalid --lang value"
        -P ${CMAKE_SOURCE_DIR}/cmake/check_cli.cmake
        -- ${_inq_emu} $<TARGET_FILE:inquisitorport> --ticks 4 --lang de)
    add_test(NAME cli_replay_smoke COMMAND ${CMAKE_COMMAND}
        -DEXPECTED_RC=0
        -DSTREAM=STDOUT
        "-DEXPECT_REGEX=^RESULT mode=replay ticks=16 seed=0x000000000000002a digest=0x37c44f5c6959c6d6 res=800x600 lang=en$"
        -P ${CMAKE_SOURCE_DIR}/cmake/check_cli.cmake
        -- ${_inq_emu} $<TARGET_FILE:inquisitorport> --replay 16 --seed 42)
    add_test(NAME cli_conflict_error COMMAND ${CMAKE_COMMAND}
        -DEXPECTED_RC=2
        -DSTREAM=STDERR
        "-DEXPECT_REGEX=mutually exclusive"
        -P ${CMAKE_SOURCE_DIR}/cmake/check_cli.cmake
        -- ${_inq_emu} $<TARGET_FILE:inquisitorport> --ticks 4 --replay 4)
    add_test(NAME cli_interactive_smoke COMMAND ${CMAKE_COMMAND}
        -DEXPECTED_RC=0
        -DSTREAM=STDOUT
        "-DEXPECT_REGEX=^RESULT mode=interactive ticks=1 frames=[1-9][0-9]* seed=0x000000000000002a digest=0x71c8577f5c8eb346 "
        -P ${CMAKE_SOURCE_DIR}/cmake/check_cli.cmake
        -- ${_inq_emu} $<TARGET_FILE:inquisitorport> --interactive --pace adaptive --max-ticks 1 --seed 42)
    set_tests_properties(cli_interactive_smoke PROPERTIES ENVIRONMENT "SDL_VIDEODRIVER=dummy")
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        add_test(NAME cli_save_requires_gamedata COMMAND ${CMAKE_COMMAND}
            -DEXPECTED_RC=2
            -DSTREAM=STDERR
            "-DEXPECT_REGEX=require --gamedata|unsupported in this environment"
            -P ${CMAKE_SOURCE_DIR}/cmake/check_cli.cmake
            -- ${_inq_emu} $<TARGET_FILE:inquisitorport> --interactive --load-save /nonexistent)
        add_test(NAME cli_dump_save_conflict COMMAND ${CMAKE_COMMAND}
            -DEXPECTED_RC=2
            -DSTREAM=STDERR
            "-DEXPECT_REGEX=mutually exclusive|cannot be combined|unsupported in this environment"
            -P ${CMAKE_SOURCE_DIR}/cmake/check_cli.cmake
            -- ${_inq_emu} $<TARGET_FILE:inquisitorport> --interactive --gamedata /nonexistent --dump-frame a.ppm --save-file b.inqs)
        add_test(NAME cli_load_save_level_conflict COMMAND ${CMAKE_COMMAND}
            -DEXPECTED_RC=2
            -DSTREAM=STDERR
            "-DEXPECT_REGEX=cannot be combined|unsupported in this environment"
            -P ${CMAKE_SOURCE_DIR}/cmake/check_cli.cmake
            -- ${_inq_emu} $<TARGET_FILE:inquisitorport> --interactive --gamedata /nonexistent --load-save b.inqs --level hillbrandt)
        add_test(NAME cli_load_save_spawn_conflict COMMAND ${CMAKE_COMMAND}
            -DEXPECTED_RC=2
            -DSTREAM=STDERR
            "-DEXPECT_REGEX=cannot be combined|unsupported in this environment"
            -P ${CMAKE_SOURCE_DIR}/cmake/check_cli.cmake
            -- ${_inq_emu} $<TARGET_FILE:inquisitorport> --interactive --gamedata /nonexistent --load-save b.inqs --spawn 100,200)
        add_test(NAME cli_load_save_class_conflict COMMAND ${CMAKE_COMMAND}
            -DEXPECTED_RC=2
            -DSTREAM=STDERR
            "-DEXPECT_REGEX=cannot be combined|unsupported in this environment"
            -P ${CMAKE_SOURCE_DIR}/cmake/check_cli.cmake
            -- ${_inq_emu} $<TARGET_FILE:inquisitorport> --interactive --gamedata /nonexistent --load-save b.inqs --class thief)
        if(CMAKE_CROSSCOMPILING)
            set_tests_properties(cli_save_requires_gamedata cli_dump_save_conflict cli_load_save_level_conflict cli_load_save_spawn_conflict cli_load_save_class_conflict PROPERTIES CROSSCOMPILING_EMULATOR "")
        endif()
    endif()
    add_test(NAME cli_pace_event_smoke COMMAND ${CMAKE_COMMAND}
        -DEXPECTED_RC=0
        -DSTREAM=STDOUT
        "-DEXPECT_REGEX=^RESULT mode=interactive ticks=0 frames=1 "
        -P ${CMAKE_SOURCE_DIR}/cmake/check_cli.cmake
        -- ${_inq_emu} $<TARGET_FILE:inquisitorport> --interactive --pace event --max-ticks 0 --seed 42)
    set_tests_properties(cli_pace_event_smoke PROPERTIES ENVIRONMENT "SDL_VIDEODRIVER=dummy")
    add_test(NAME cli_pace_event_maxticks_error COMMAND ${CMAKE_COMMAND}
        -DEXPECTED_RC=2
        -DSTREAM=STDERR
        "-DEXPECT_REGEX=at most --max-ticks 0"
        -P ${CMAKE_SOURCE_DIR}/cmake/check_cli.cmake
        -- ${_inq_emu} $<TARGET_FILE:inquisitorport> --interactive --pace event --max-ticks 1)
    add_test(NAME cli_pace_ticks_error COMMAND ${CMAKE_COMMAND}
        -DEXPECTED_RC=2
        -DSTREAM=STDERR
        "-DEXPECT_REGEX=require --interactive"
        -P ${CMAKE_SOURCE_DIR}/cmake/check_cli.cmake
        -- ${_inq_emu} $<TARGET_FILE:inquisitorport> --ticks 4 --pace adaptive)
    add_test(NAME cli_class_invalid_error COMMAND ${CMAKE_COMMAND}
        -DEXPECTED_RC=2
        -DSTREAM=STDERR
        "-DEXPECT_REGEX=invalid --class value"
        -P ${CMAKE_SOURCE_DIR}/cmake/check_cli.cmake
        -- ${_inq_emu} $<TARGET_FILE:inquisitorport> --interactive --gamedata /nonexistent --class bard)
    add_test(NAME cli_class_requires_gamedata COMMAND ${CMAKE_COMMAND}
        -DEXPECTED_RC=2
        -DSTREAM=STDERR
        "-DEXPECT_REGEX=requires --gamedata"
        -P ${CMAKE_SOURCE_DIR}/cmake/check_cli.cmake
        -- ${_inq_emu} $<TARGET_FILE:inquisitorport> --interactive --class priest)
    add_test(NAME cli_menu_requires_interactive COMMAND ${CMAKE_COMMAND}
        -DEXPECTED_RC=2
        -DSTREAM=STDERR
        "-DEXPECT_REGEX=requires --interactive"
        -P ${CMAKE_SOURCE_DIR}/cmake/check_cli.cmake
        -- ${_inq_emu} $<TARGET_FILE:inquisitorport> --menu)
    add_test(NAME cli_menu_requires_gamedata COMMAND ${CMAKE_COMMAND}
        -DEXPECTED_RC=2
        -DSTREAM=STDERR
        "-DEXPECT_REGEX=requires --gamedata"
        -P ${CMAKE_SOURCE_DIR}/cmake/check_cli.cmake
        -- ${_inq_emu} $<TARGET_FILE:inquisitorport> --interactive --menu)
    add_test(NAME cli_menu_class_conflict COMMAND ${CMAKE_COMMAND}
        -DEXPECTED_RC=2
        -DSTREAM=STDERR
        "-DEXPECT_REGEX=cannot be combined"
        -P ${CMAKE_SOURCE_DIR}/cmake/check_cli.cmake
        -- ${_inq_emu} $<TARGET_FILE:inquisitorport> --interactive --gamedata /nonexistent --menu --class thief)
    add_test(NAME cli_menu_pace_event_conflict COMMAND ${CMAKE_COMMAND}
        -DEXPECTED_RC=2
        -DSTREAM=STDERR
        "-DEXPECT_REGEX=cannot be combined"
        -P ${CMAKE_SOURCE_DIR}/cmake/check_cli.cmake
        -- ${_inq_emu} $<TARGET_FILE:inquisitorport> --interactive --gamedata /nonexistent --menu --pace event)
    add_test(NAME cli_eternal_smoke COMMAND ${CMAKE_COMMAND}
        -DEXPECTED_RC=0
        -DSTREAM=STDOUT
        "-DEXPECT_REGEX=^RESULT mode=ticks ticks=16 seed=0x000000000000002a digest=0x37c44f5c6959c6d6 res=800x600 lang=en eternal_digest=0x[0-9a-f]+ tier=Heretic players=4 iron=1$"
        -P ${CMAKE_SOURCE_DIR}/cmake/check_cli.cmake
        -- ${_inq_emu} $<TARGET_FILE:inquisitorport> --ticks 16 --seed 42 --eternal --eternal-tier heretic --players 4 --iron-inquisitor)
    add_test(NAME cli_eternal_tier_requires_eternal COMMAND ${CMAKE_COMMAND}
        -DEXPECTED_RC=2
        -DSTREAM=STDERR
        "-DEXPECT_REGEX=require --eternal"
        -P ${CMAKE_SOURCE_DIR}/cmake/check_cli.cmake
        -- ${_inq_emu} $<TARGET_FILE:inquisitorport> --ticks 4 --eternal-tier heretic)
    add_test(NAME cli_eternal_players_bounds COMMAND ${CMAKE_COMMAND}
        -DEXPECTED_RC=2
        -DSTREAM=STDERR
        "-DEXPECT_REGEX=invalid --players value"
        -P ${CMAKE_SOURCE_DIR}/cmake/check_cli.cmake
        -- ${_inq_emu} $<TARGET_FILE:inquisitorport> --ticks 4 --eternal --players 9)
    if(CMAKE_CROSSCOMPILING)
        set_tests_properties(cli_version cli_usage_error cli_ticks_smoke cli_lang_valid cli_lang_invalid cli_replay_smoke cli_conflict_error cli_interactive_smoke cli_pace_event_smoke cli_pace_event_maxticks_error cli_pace_ticks_error cli_class_invalid_error cli_class_requires_gamedata cli_menu_requires_interactive cli_menu_requires_gamedata cli_menu_class_conflict cli_menu_pace_event_conflict cli_eternal_smoke cli_eternal_tier_requires_eternal cli_eternal_players_bounds PROPERTIES CROSSCOMPILING_EMULATOR "")
    endif()
else()
    message(STATUS "Cross-compiling without CMAKE_CROSSCOMPILING_EMULATOR: skipping target-binary tests")
endif()

add_test(NAME no_cxx COMMAND ${CMAKE_COMMAND} -DINQ_ROOT=${CMAKE_SOURCE_DIR} -P ${CMAKE_SOURCE_DIR}/cmake/no_cxx.cmake)
if(CMAKE_CROSSCOMPILING)
    add_test(NAME check_clean COMMAND /bin/sh ${CMAKE_SOURCE_DIR}/tools/check-clean.sh --allow-self-check ${CMAKE_SOURCE_DIR})
else()
    add_test(NAME check_clean COMMAND $<TARGET_FILE:check_clean_tool> ${CMAKE_SOURCE_DIR})
endif()
set_tests_properties(check_clean PROPERTIES LABELS "clean")

add_test(NAME perf_budgets_documented COMMAND ${CMAKE_COMMAND} -DINQ_ROOT=${CMAKE_SOURCE_DIR} -P ${CMAKE_SOURCE_DIR}/cmake/perf_budgets.cmake)
# Runtime perf budget tests arrive in L0-06.
set_tests_properties(perf_budgets_documented PROPERTIES LABELS "doc")

if(CMAKE_CROSSCOMPILING)
    set_tests_properties(no_cxx check_clean perf_budgets_documented PROPERTIES CROSSCOMPILING_EMULATOR "")
endif()
