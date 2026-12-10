set(CMAKE_SYSTEM_NAME Windows)
set(CMAKE_SYSTEM_PROCESSOR x86_64)

find_program(_mingw_c_compiler NAMES x86_64-w64-mingw32-gcc-posix x86_64-w64-mingw32-gcc)
find_program(_mingw_cxx_compiler NAMES x86_64-w64-mingw32-g++-posix x86_64-w64-mingw32-g++)
find_program(_mingw_rc_compiler NAMES x86_64-w64-mingw32-windres)

if(_mingw_c_compiler)
    set(CMAKE_C_COMPILER "${_mingw_c_compiler}")
else()
    set(CMAKE_C_COMPILER x86_64-w64-mingw32-gcc)
endif()

if(_mingw_cxx_compiler)
    set(CMAKE_CXX_COMPILER "${_mingw_cxx_compiler}")
else()
    set(CMAKE_CXX_COMPILER x86_64-w64-mingw32-g++)
endif()

if(_mingw_rc_compiler)
    set(CMAKE_RC_COMPILER "${_mingw_rc_compiler}")
else()
    set(CMAKE_RC_COMPILER x86_64-w64-mingw32-windres)
endif()

# Derive the MinGW sysroot dynamically from the cross-compiler so the
# toolchain works across distros (Debian/Ubuntu/Arch /usr/x86_64-w64-mingw32,
# Fedora /usr/x86_64-w64-mingw32/sys-root/mingw, Alpine, or custom installs).
if(IS_ABSOLUTE "${CMAKE_CXX_COMPILER}" AND EXISTS "${CMAKE_CXX_COMPILER}")
    set(_mingw_cxx_exe "${CMAKE_CXX_COMPILER}")
else()
    find_program(_mingw_cxx_exe NAMES ${CMAKE_CXX_COMPILER})
endif()
if(_mingw_cxx_exe)
    execute_process(
        COMMAND "${_mingw_cxx_exe}" -print-file-name=libws2_32.a
        OUTPUT_VARIABLE _mingw_ws2_lib
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_QUIET
    )
    if(_mingw_ws2_lib AND EXISTS "${_mingw_ws2_lib}")
        get_filename_component(_mingw_ws2_real "${_mingw_ws2_lib}" REALPATH)
        get_filename_component(_mingw_lib_dir "${_mingw_ws2_real}" DIRECTORY)
        get_filename_component(_mingw_sysroot "${_mingw_lib_dir}" DIRECTORY)
        set(CMAKE_FIND_ROOT_PATH "${_mingw_sysroot}")
    endif()
    if(NOT CMAKE_FIND_ROOT_PATH)
        execute_process(
            COMMAND "${_mingw_cxx_exe}" -print-sysroot
            OUTPUT_VARIABLE _mingw_sysroot
            OUTPUT_STRIP_TRAILING_WHITESPACE
            ERROR_QUIET
        )
        if(_mingw_sysroot AND EXISTS "${_mingw_sysroot}")
            set(CMAKE_FIND_ROOT_PATH "${_mingw_sysroot}")
        endif()
    endif()
endif()

set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY BOTH)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE BOTH)
