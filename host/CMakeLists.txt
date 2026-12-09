cmake_minimum_required(VERSION 3.21)
project(psb_host LANGUAGES C CXX)

option(BUILD_GUI "Build Qt Quick GUIs (requires Qt 6.x)" OFF)
option(BUILD_APPS "Build interactive operator apps (psb_demo_cli, psb_demo_tui, psb_demo_gui)" ON)
option(BUILD_FACTORY "Build factory calibration tool" ON)
option(BUILD_SERVICE "Build psb-svc headless service and psbctl" OFF)
option(BUILD_MONITOR "Build standalone psb-monitor web server" ON)
set(BUILD_SHARED_LIBS OFF CACHE BOOL "Build shared libraries (default OFF → static ModbusLib)")

set(PSB_FIRMWARE_INCLUDE_DIR "${CMAKE_SOURCE_DIR}/../include")
set(PSB_SHARED_QML_DIR "${CMAKE_SOURCE_DIR}/apps/shared_qml")

include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/deps_cache.cmake)
include(FetchContent)

# ModbusLib — cross-platform C++ Modbus library (RTU client)
FetchContent_Declare(modbuslib
    GIT_REPOSITORY https://github.com/serhmarch/ModbusLib.git
    GIT_TAG v0.4.8
)
set(MB_QT_ENABLED OFF CACHE BOOL "" FORCE)
set(MB_EXAMPLES_ENABLED OFF CACHE BOOL "" FORCE)
set(MB_TESTS_ENABLED OFF CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(modbuslib)

# Workaround: ModbusLib uses Win32 headers with mixed case (e.g. <Windows.h>,
# <WS2tcpip.h>) but MinGW headers on case-sensitive Linux filesystems are
# lowercase (<windows.h>, <ws2tcpip.h>).
if(MINGW)
    set(MB_CASE_FIXES
        "Windows.h|windows.h"
        "WS2tcpip.h|ws2tcpip.h"
    )
    foreach(MBFILE IN ITEMS
        "${modbuslib_SOURCE_DIR}/src/win/ModbusSerialPort_p_win.h"
        "${modbuslib_SOURCE_DIR}/src/win/Modbus_win.cpp"
        "${modbuslib_SOURCE_DIR}/src/win/ModbusTCP_win.h"
    )
        file(READ "${MBFILE}" MBFBUF)
        foreach(MBPAIR IN LISTS MB_CASE_FIXES)
            string(REPLACE "|" ";" MBPAIR "${MBPAIR}")
            list(GET MBPAIR 0 MBFROM)
            list(GET MBPAIR 1 MBTO)
            string(REPLACE "<${MBFROM}>" "<${MBTO}>" MBFBUF "${MBFBUF}")
        endforeach()
        file(WRITE "${MBFILE}" "${MBFBUF}")
    endforeach()

    # MinGW on case-sensitive Linux filesystems has lowercase library names
    # (libws2_32.a) but CMake's Windows platform module generates mixed-case
    # -l flags (-lWs2_32). Discover each library dynamically via the compiler
    # and create case-mapped symlinks (works across Debian/Ubuntu, Fedora, Arch,
    # Alpine, and custom sysroots without hardcoding distro paths).
    set(MINGW_CASE_DIR "${CMAKE_BINARY_DIR}/mingw-case-libs")
    file(MAKE_DIRECTORY "${MINGW_CASE_DIR}")
    foreach(LIB Ws2_32 Winmm Setupapi)
        string(TOLOWER "${LIB}" LOWER_NAME)
        set(_mingw_lib_path "")
        execute_process(
            COMMAND "${CMAKE_CXX_COMPILER}" -print-file-name=lib${LOWER_NAME}.a
            OUTPUT_VARIABLE _mingw_lib_candidate
            OUTPUT_STRIP_TRAILING_WHITESPACE
            RESULT_VARIABLE _mingw_lib_rc
        )
        if(_mingw_lib_rc EQUAL 0 AND EXISTS "${_mingw_lib_candidate}")
            set(_mingw_lib_path "${_mingw_lib_candidate}")
        else()
            find_library(MINGW_LIB_${LIB} NAMES ${LOWER_NAME})
            if(MINGW_LIB_${LIB} AND EXISTS "${MINGW_LIB_${LIB}}")
                set(_mingw_lib_path "${MINGW_LIB_${LIB}}")
            endif()
        endif()
        if(NOT _mingw_lib_path OR NOT EXISTS "${_mingw_lib_path}")
            message(FATAL_ERROR
                "MinGW case-mapping failed: could not locate lib${LOWER_NAME}.a "
                "using ${CMAKE_CXX_COMPILER}. Ensure mingw-w64 runtime libraries are installed.")
        endif()
        get_filename_component(_mingw_lib_real "${_mingw_lib_path}" REALPATH)
        execute_process(
            COMMAND ${CMAKE_COMMAND} -E create_symlink
            "${_mingw_lib_real}"
            "${MINGW_CASE_DIR}/lib${LIB}.a"
        )
    endforeach()
    link_directories("${MINGW_CASE_DIR}")
endif()

set(MODBUSLIB_INCLUDE_DIR ${modbuslib_SOURCE_DIR}/src)

# CLI11 — header-only argument parser (used by psb-svc, psb-gateway, psbctl, and psb_demo_cli/tui)
FetchContent_Declare(cli11
    GIT_REPOSITORY https://github.com/CLIUtils/CLI11.git
    GIT_TAG v2.4.2
)
FetchContent_MakeAvailable(cli11)

# toml++ — header-only TOML parser
FetchContent_Declare(tomlplusplus
    GIT_REPOSITORY https://github.com/marzer/tomlplusplus.git
    GIT_TAG v3.4.0
)
FetchContent_MakeAvailable(tomlplusplus)

if(BUILD_APPS)
    # ftxui — C++ TUI library
    FetchContent_Declare(ftxui
        GIT_REPOSITORY https://github.com/ArthurSonzogni/FTXUI.git
        GIT_TAG v5.0.0
    )
    set(FTXUI_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
    set(FTXUI_BUILD_DOCS OFF CACHE BOOL "" FORCE)
    FetchContent_MakeAvailable(ftxui)
endif()

# Catch2 — test framework
FetchContent_Declare(Catch2
    GIT_REPOSITORY https://github.com/catchorg/Catch2.git
    GIT_TAG v3.7.1
)
FetchContent_MakeAvailable(Catch2)

if(BUILD_GUI)
    find_package(Qt6 REQUIRED COMPONENTS Core SerialPort Quick QuickControls2 Charts PrintSupport)
endif()

if(BUILD_SERVICE OR BUILD_MONITOR)
    find_package(Threads REQUIRED)
endif()

if(BUILD_SERVICE)
    find_package(Protobuf REQUIRED)
    find_package(gRPC QUIET)
    if(NOT gRPC_FOUND)
        find_package(PkgConfig REQUIRED)
        pkg_check_modules(GRPCPP REQUIRED IMPORTED_TARGET grpc++)
        find_program(GRPC_CPP_PLUGIN grpc_cpp_plugin REQUIRED)

        add_library(gRPC::grpc++ INTERFACE IMPORTED)
        target_link_libraries(gRPC::grpc++ INTERFACE PkgConfig::GRPCPP)

        add_executable(gRPC::grpc_cpp_plugin IMPORTED)
        set_target_properties(gRPC::grpc_cpp_plugin PROPERTIES
            IMPORTED_LOCATION "${GRPC_CPP_PLUGIN}"
        )
    endif()
endif()

if(BUILD_SERVICE OR BUILD_MONITOR)
    # Jsoncpp — required by Drogon. Provide the dependency explicitly so
    # edge-appliance/headless/MinGW builds do not depend on a host package.
    FetchContent_Declare(jsoncpp
        GIT_REPOSITORY https://github.com/open-source-parsers/jsoncpp.git
        GIT_TAG 1.9.6
    )
    set(JSONCPP_WITH_TESTS OFF CACHE BOOL "" FORCE)
    set(JSONCPP_WITH_POST_BUILD_UNITTEST OFF CACHE BOOL "" FORCE)
    set(JSONCPP_WITH_WARNING_AS_ERROR OFF CACHE BOOL "" FORCE)
    FetchContent_MakeAvailable(jsoncpp)
    set(JSONCPP_INCLUDE_DIRS "${jsoncpp_SOURCE_DIR}/include" CACHE PATH "" FORCE)
    set(JSONCPP_LIBRARIES jsoncpp_static CACHE STRING "" FORCE)

    # ZLIB — required by Drogon and psb-monitor. Use system package on native
    # builds when available; fall back to FetchContent (e.g. MinGW cross-compile).
    if(NOT MINGW)
        find_package(ZLIB QUIET)
    endif()
    if(NOT ZLIB_FOUND)
        FetchContent_Declare(zlib
            GIT_REPOSITORY https://github.com/madler/zlib.git
            GIT_TAG v1.3.1
        )
        set(ZLIB_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
        set(SKIP_INSTALL_ALL ON CACHE BOOL "" FORCE)
        FetchContent_MakeAvailable(zlib)
        target_include_directories(zlibstatic PUBLIC
            "$<BUILD_INTERFACE:${zlib_SOURCE_DIR}>"
            "$<BUILD_INTERFACE:${zlib_BINARY_DIR}>"
        )
        set(ZLIB_INCLUDE_DIR "${zlib_SOURCE_DIR}" CACHE PATH "" FORCE)
        set(ZLIB_LIBRARY zlibstatic CACHE STRING "" FORCE)
        if(NOT TARGET ZLIB::ZLIB)
            add_library(ZLIB::ZLIB INTERFACE IMPORTED)
            set_target_properties(ZLIB::ZLIB PROPERTIES
                INTERFACE_INCLUDE_DIRECTORIES "${zlib_SOURCE_DIR};${zlib_BINARY_DIR}"
                INTERFACE_LINK_LIBRARIES "$<BUILD_INTERFACE:zlibstatic>"
            )
        endif()
    endif()

    if(BUILD_MONITOR)
        if(NOT MINGW)
            find_package(SQLite3 QUIET)
        endif()
        if(SQLite3_FOUND)
            if(NOT TARGET SQLite3::SQLite3 AND TARGET SQLite::SQLite3)
                add_library(SQLite3::SQLite3 ALIAS SQLite::SQLite3)
            endif()
        else()
            FetchContent_Declare(sqlite3_amalgamation
                URL https://www.sqlite.org/2024/sqlite-amalgamation-3470200.zip
                DOWNLOAD_EXTRACT_TIMESTAMP TRUE
            )
            FetchContent_MakeAvailable(sqlite3_amalgamation)
            add_library(sqlite3_static STATIC "${sqlite3_amalgamation_SOURCE_DIR}/sqlite3.c")
            target_include_directories(sqlite3_static PUBLIC "${sqlite3_amalgamation_SOURCE_DIR}")
            target_compile_definitions(sqlite3_static PRIVATE
                SQLITE_THREADSAFE=1
                SQLITE_ENABLE_FTS5
            )
            if(UNIX AND NOT APPLE)
                target_link_libraries(sqlite3_static PRIVATE dl)
            endif()
            add_library(SQLite3::SQLite3 ALIAS sqlite3_static)
        endif()
    endif()

    # Drogon — production HTTP framework for psb-gateway and psb-monitor.
    FetchContent_Declare(drogon
        GIT_REPOSITORY https://github.com/drogonframework/drogon.git
        GIT_TAG v1.9.11
    )
    set(BUILD_CTL OFF CACHE BOOL "" FORCE)
    set(BUILD_C-ARES OFF CACHE BOOL "" FORCE)
    set(BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
    set(BUILD_ORM OFF CACHE BOOL "" FORCE)
    set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
    set(BUILD_TESTING OFF CACHE BOOL "" FORCE)
    if(MINGW)
        # Prevent Drogon/Trantor from picking up host Linux optional libraries.
        set(BUILD_BROTLI OFF CACHE BOOL "" FORCE)
        set(BUILD_YAML_CONFIG OFF CACHE BOOL "" FORCE)
        set(TRANTOR_USE_TLS "none" CACHE STRING "" FORCE)
        set(CMAKE_DISABLE_FIND_PACKAGE_OpenSSL ON CACHE BOOL "" FORCE)
        set(CMAKE_DISABLE_FIND_PACKAGE_Botan ON CACHE BOOL "" FORCE)
        set(CMAKE_DISABLE_FIND_PACKAGE_Hiredis ON CACHE BOOL "" FORCE)
        set(CMAKE_DISABLE_FIND_PACKAGE_Brotli ON CACHE BOOL "" FORCE)
        set(CMAKE_DISABLE_FIND_PACKAGE_yaml-cpp ON CACHE BOOL "" FORCE)
    endif()
    FetchContent_MakeAvailable(drogon)
    if(TARGET drogon AND NOT TARGET Drogon::Drogon)
        add_library(Drogon::Drogon ALIAS drogon)
    endif()
endif()

if(BUILD_FACTORY)
    # daniele77/cli — header-only Cisco-style REPL
    FetchContent_Declare(daniele77cli
        GIT_REPOSITORY https://github.com/daniele77/cli.git
        GIT_TAG v2.2.0
    )
    FetchContent_MakeAvailable(daniele77cli)

    # Workaround: cli/detail/rang.h includes <VersionHelpers.h> (Win32's
    # mixed-case convention) but MinGW headers on case-sensitive Linux
    # filesystems are lowercase (<versionhelpers.h>) — same class of issue
    # as the ModbusLib case-fixes above.
    if(MINGW)
        set(DANIELE77CLI_CASE_DIR "${CMAKE_BINARY_DIR}/mingw-case-includes")
        file(MAKE_DIRECTORY "${DANIELE77CLI_CASE_DIR}")
        find_file(MINGW_VERSIONHELPERS_H
            NAMES versionhelpers.h
            HINTS ${CMAKE_FIND_ROOT_PATH}
            PATH_SUFFIXES include
        )
        if(NOT MINGW_VERSIONHELPERS_H OR NOT EXISTS "${MINGW_VERSIONHELPERS_H}")
            execute_process(
                COMMAND "${CMAKE_CXX_COMPILER}" -print-file-name=libws2_32.a
                OUTPUT_VARIABLE _mingw_ws2_for_inc
                OUTPUT_STRIP_TRAILING_WHITESPACE
                ERROR_QUIET
            )
            if(_mingw_ws2_for_inc AND EXISTS "${_mingw_ws2_for_inc}")
                get_filename_component(_mingw_ws2_real "${_mingw_ws2_for_inc}" REALPATH)
                get_filename_component(_mingw_lib_dir "${_mingw_ws2_real}" DIRECTORY)
                get_filename_component(_mingw_root_dir "${_mingw_lib_dir}" DIRECTORY)
                if(EXISTS "${_mingw_root_dir}/include/versionhelpers.h")
                    set(MINGW_VERSIONHELPERS_H "${_mingw_root_dir}/include/versionhelpers.h")
                endif()
            endif()
        endif()
        if(NOT MINGW_VERSIONHELPERS_H OR NOT EXISTS "${MINGW_VERSIONHELPERS_H}")
            message(FATAL_ERROR
                "MinGW case-mapping failed: could not locate versionhelpers.h "
                "for daniele77/cli. Ensure mingw-w64 headers are installed.")
        endif()
        get_filename_component(_mingw_vh_real "${MINGW_VERSIONHELPERS_H}" REALPATH)
        execute_process(
            COMMAND ${CMAKE_COMMAND} -E create_symlink
            "${_mingw_vh_real}"
            "${DANIELE77CLI_CASE_DIR}/VersionHelpers.h"
        )
        include_directories(BEFORE SYSTEM "${DANIELE77CLI_CASE_DIR}")
    endif()
endif()

include(${CMAKE_SOURCE_DIR}/cmake/tool_version.cmake)
enable_testing()

add_subdirectory(libs/psb_modbus_core)
if(BUILD_SERVICE OR BUILD_MONITOR)
    add_subdirectory(libs/psb_service_core)
endif()
if(BUILD_SERVICE)
    add_subdirectory(libs/psb_service_grpc)
    add_subdirectory(services/psb_gateway)
    add_subdirectory(services/psb_svc)
    add_subdirectory(services/psbctl)
endif()
if(BUILD_MONITOR)
    add_subdirectory(services/psb_monitor)
endif()
if(BUILD_APPS)
    add_subdirectory(apps/psb_demo_app)
endif()
if(BUILD_FACTORY)
    add_subdirectory(apps/psb_factory_tool)
endif()
