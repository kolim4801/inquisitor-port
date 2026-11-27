cmake_minimum_required(VERSION 3.20)

file(GLOB_RECURSE _all_files
    "${INQ_ROOT}/src/*" "${INQ_ROOT}/tests/*" "${INQ_ROOT}/tools/*"
)
set(_cxx_exts
    .cpp .cc .cp .cxx .c++ .cppm .ccm .cxxm .c++m
    .ixx .mpp .mxx .hpp .hh .hxx .h++ .ipp .tpp .txx
)
set(_cxx)
foreach(_p IN LISTS _all_files)
    get_filename_component(_ext "${_p}" LAST_EXT)
    if(_ext STREQUAL ".C")
        list(APPEND _cxx "${_p}")
    else()
        string(TOLOWER "${_ext}" _ext_lc)
        if(_ext_lc IN_LIST _cxx_exts)
            list(APPEND _cxx "${_p}")
        endif()
    endif()
endforeach()

if(_cxx)
    message(FATAL_ERROR "C++ files are forbidden: ${_cxx}")
endif()
