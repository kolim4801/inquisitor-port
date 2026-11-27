set(_plan_path "${INQ_ROOT}/docs/plan/MASTER-PLAN.md")
file(READ "${_plan_path}" _plan)

set(_budget_patterns
    "## 6\\. Khadas VIM1S budgets"
    "Gameplay process RSS, steady / peak[^\n]*<= 256 MiB / <= 448 MiB"
    "Cgroup memory limit / swap[^\n]*<= 512 MiB[^\n]*no swap"
    "Sprite/tile LRU cache[^\n]*<= 64 MiB"
    "Indexed text/dialogue cache[^\n]*<= 8 MiB"
    "GLES2 gameplay[^\n]*>= 30 fps[^\n]*33\\.4 ms[^\n]*50 ms"
    "Software fallback gameplay[^\n]*>= 25 fps[^\n]*40 ms[^\n]*66\\.7 ms"
    "Sim \\+ AI \\+ scripts[^\n]*<= 8 ms/tick[^\n]*<= 12 ms/tick"
    "CPU gameplay[^\n]*<= 1\\.5[^\n]*<= 2\\.0"
    "Cold launch / area load on eMMC[^\n]*<= 5 s / <= 5 s"
    "Atomic save write[^\n]*<= 1 s"
    "Stripped engine binary[^\n]*<= 8 MiB"
    "Static-menu idle CPU[^\n]*<= 1%"
)
foreach(_pat IN LISTS _budget_patterns)
    string(REGEX MATCH "${_pat}" _hit "${_plan}")
    if(_hit STREQUAL "")
        message(FATAL_ERROR "Missing performance budget pattern '${_pat}' in ${_plan_path}")
    endif()
endforeach()
