cmake_minimum_required(VERSION 3.21)
project(psb_tools LANGUAGES CXX)

option(BUILD_GUI "Build Qt Quick GUIs (requires Qt 6.x)" OFF)
option(BUILD_FACTORY "Build factory calibration tool" ON)
option(BUILD_SERVICE "Build psb-svc headless service and psbctl" OFF)
set(BUILD_SHARED_LIBS OFF CACHE BOOL "Build shared libraries (default OFF → static ModbusLib)")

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
    # -l flags (-lWs2_32). Create case-mapped symlinks.
    set(MINGW_CASE_DIR "${CMAKE_BINARY_DIR}/mingw-case-libs")
    file(MAKE_DIRECTORY "${MINGW_CASE_DIR}")
    foreach(LIB Ws2_32 Winmm Setupapi)
        string(TOLOWER "${LIB}" LOWER_NAME)
        execute_process(
            COMMAND ${CMAKE_COMMAND} -E create_symlink
            "/usr/x86_64-w64-mingw32/lib/lib${LOWER_NAME}.a"
            "${MINGW_CASE_DIR}/lib${LIB}.a"
        )
    endforeach()
    link_directories("${MINGW_CASE_DIR}")
endif()

set(MODBUSLIB_INCLUDE_DIR ${modbuslib_SOURCE_DIR}/src)

# CLI11 — header-only argument parser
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

# ftxui — C++ TUI library
FetchContent_Declare(ftxui
    GIT_REPOSITORY https://github.com/ArthurSonzogni/FTXUI.git
    GIT_TAG v5.0.0
)
set(FTXUI_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(FTXUI_BUILD_DOCS OFF CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(ftxui)

# Catch2 — test framework
FetchContent_Declare(Catch2
    GIT_REPOSITORY https://github.com/catchorg/Catch2.git
    GIT_TAG v3.7.1
)
FetchContent_MakeAvailable(Catch2)

if(BUILD_GUI)
    find_package(Qt6 REQUIRED COMPONENTS Core SerialPort Quick QuickControls2 Charts PrintSupport)
endif()

if(BUILD_SERVICE)
    find_package(Threads REQUIRED)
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

    # Jsoncpp — required by Drogon. Provide the dependency explicitly so
    # edge-appliance/headless builds do not depend on a host package being installed.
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

    # Drogon — production HTTP gateway framework for psb-gateway.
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
        execute_process(
            COMMAND ${CMAKE_COMMAND} -E create_symlink
            "/usr/x86_64-w64-mingw32/include/versionhelpers.h"
            "${DANIELE77CLI_CASE_DIR}/VersionHelpers.h"
        )
        include_directories(BEFORE SYSTEM "${DANIELE77CLI_CASE_DIR}")
    endif()
endif()

include(${CMAKE_SOURCE_DIR}/cmake/tool_version.cmake)
enable_testing()

add_subdirectory(psb_modbus_core)
if(BUILD_SERVICE)
    add_subdirectory(psb_service_core)
    add_subdirectory(psb_service_grpc)
    add_subdirectory(psb_gateway)
    add_subdirectory(psb_svc)
    add_subdirectory(psbctl)
endif()
add_subdirectory(psb_demo_app)

if(BUILD_FACTORY)
    add_subdirectory(factory/07_instrumental_cal/psb_factory_tool)
endif()
