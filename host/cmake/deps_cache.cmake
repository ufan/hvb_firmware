# SPDX-License-Identifier: Apache-2.0
#
# Shared offline source cache for CMake FetchContent dependencies.
#
# Resolution order for PSB_DEPS_CACHE_DIR:
#   1. -DPSB_DEPS_CACHE_DIR=/path/to/cache (CMake cache/CLI variable)
#   2. $ENV{PSB_DEPS_CACHE_DIR}
#   3. <WKSPC_ROOT>/.cache/psb-deps discovered via `git rev-parse --git-common-dir`
#      (works automatically inside isolated git worktrees / `Workspace: "share"`).
#
# When populated, read-only dependencies bind directly via
# FETCHCONTENT_SOURCE_DIR_<NAME> (zero network I/O, zero source duplication,
# while keeping per-preset/per-worktree binary build dirs isolated).
# Because upstream ModbusLib writes `src/Modbus_config.h` into its own source
# directory during configure, `modbuslib-src` (1.5 MB) is copied per binaryDir.

if(NOT PSB_DEPS_CACHE_DIR AND DEFINED ENV{PSB_DEPS_CACHE_DIR} AND NOT "$ENV{PSB_DEPS_CACHE_DIR}" STREQUAL "")
    set(PSB_DEPS_CACHE_DIR "$ENV{PSB_DEPS_CACHE_DIR}")
endif()

if(NOT PSB_DEPS_CACHE_DIR)
    find_package(Git QUIET)
    if(GIT_FOUND)
        execute_process(
            COMMAND "${GIT_EXECUTABLE}" -C "${CMAKE_CURRENT_SOURCE_DIR}" rev-parse --git-common-dir
            OUTPUT_VARIABLE _psb_git_common_dir
            OUTPUT_STRIP_TRAILING_WHITESPACE
            ERROR_QUIET
            RESULT_VARIABLE _psb_git_rc
        )
        if(_psb_git_rc EQUAL 0 AND NOT "${_psb_git_common_dir}" STREQUAL "")
            get_filename_component(_psb_git_common_abs "${_psb_git_common_dir}" ABSOLUTE BASE_DIR "${CMAKE_CURRENT_SOURCE_DIR}")
            get_filename_component(_psb_main_repo "${_psb_git_common_abs}" DIRECTORY)
            get_filename_component(_psb_wkspc_root "${_psb_main_repo}" DIRECTORY)
            if(EXISTS "${_psb_wkspc_root}/.cache/psb-deps")
                set(PSB_DEPS_CACHE_DIR "${_psb_wkspc_root}/.cache/psb-deps")
            endif()
        endif()
    endif()
endif()

if(PSB_DEPS_CACHE_DIR AND EXISTS "${PSB_DEPS_CACHE_DIR}")
    message(STATUS "Using PSB offline dependency source cache: ${PSB_DEPS_CACHE_DIR}")

    # Read-only dependencies: share source tree directly across presets/worktrees.
    foreach(_dep_pair IN ITEMS
        "cli11|CLI11"
        "tomlplusplus|TOMLPLUSPLUS"
        "ftxui|FTXUI"
        "catch2|CATCH2"
        "jsoncpp|JSONCPP"
        "drogon|DROGON"
        "daniele77cli|DANIELE77CLI"
        "pdf-writer|PDF_WRITER"
    )
        string(REPLACE "|" ";" _pair_list "${_dep_pair}")
        list(GET _pair_list 0 _dep_dir)
        list(GET _pair_list 1 _dep_var)
        if(EXISTS "${PSB_DEPS_CACHE_DIR}/${_dep_dir}-src/CMakeLists.txt"
           AND NOT DEFINED FETCHCONTENT_SOURCE_DIR_${_dep_var})
            set(FETCHCONTENT_SOURCE_DIR_${_dep_var}
                "${PSB_DEPS_CACHE_DIR}/${_dep_dir}-src"
                CACHE PATH "Offline cached source for ${_dep_dir}"
            )
        endif()
    endforeach()

    # ModbusLib writes src/Modbus_config.h in-source during configure (and MinGW
    # normalizes Win32 header case), so stage a private 1.5 MB copy per build dir.
    if(EXISTS "${PSB_DEPS_CACHE_DIR}/modbuslib-src/CMakeLists.txt"
       AND NOT DEFINED FETCHCONTENT_SOURCE_DIR_MODBUSLIB)
        set(_mb_local_src "${CMAKE_BINARY_DIR}/_deps/modbuslib-src")
        if(NOT EXISTS "${_mb_local_src}/CMakeLists.txt")
            file(MAKE_DIRECTORY "${CMAKE_BINARY_DIR}/_deps")
            execute_process(
                COMMAND "${CMAKE_COMMAND}" -E copy_directory
                "${PSB_DEPS_CACHE_DIR}/modbuslib-src"
                "${_mb_local_src}"
            )
        endif()
        set(FETCHCONTENT_SOURCE_DIR_MODBUSLIB
            "${_mb_local_src}"
            CACHE PATH "Per-build staged source copy for modbuslib"
        )
    endif()
endif()
