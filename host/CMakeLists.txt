cmake_minimum_required(VERSION 3.21)
project(psb_host LANGUAGES C CXX)

option(BUILD_FACTORY "Build Tier 1 factory CLI & REPL (psb-factory)" ON)
option(BUILD_FACTORY_TUI "Build Tier 1 guided calibration TUI & PDF exporter (psb-calib)" ON)
option(BUILD_DESKTOP_TUI "Build Tier 2 standalone TUI (psb-tui)" ON)
option(BUILD_DESKTOP_GUI "Build Tier 2 standalone GUI (psb-desktop)" ON)
option(BUILD_SERVICE "Build Tier 3 Linux central service (psb-svc, psb-gateway, psbctl)" ON)
option(BUILD_SDK_INSTALL "Enable install rules and PsbConfig.cmake export for Tier 0 SDK" ON)
set(BUILD_SHARED_LIBS OFF CACHE BOOL "Build shared libraries (default OFF → static ModbusLib)")

include(CTest)
include(GNUInstallDirs)

set(PSB_FIRMWARE_INCLUDE_DIR "${CMAKE_SOURCE_DIR}/../include")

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
set(MB_NO_INSTALL ON CACHE BOOL "" FORCE)
set(MB_C_SUPPORT_DISABLE ON CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(modbuslib)

# Isolate bundled serhmarch/ModbusLib so it never collides with an external
# stephane/libmodbus (-lmodbus) library or leaks global C symbols.
set_target_properties(modbus PROPERTIES
    OUTPUT_NAME psb_bundled_modbuslib
    EXPORT_NAME detail_modbuslib
    POSITION_INDEPENDENT_CODE ON
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN ON
)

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

# toml++ — header-only TOML parser (exported via PsbTargets for Psb::Core)
FetchContent_Declare(tomlplusplus
    GIT_REPOSITORY https://github.com/marzer/tomlplusplus.git
    GIT_TAG v3.4.0
)
FetchContent_MakeAvailable(tomlplusplus)

# CLI11 — header-only argument parser (used by psb-factory, psb-tui, psb-desktop, psb-svc, psb-gateway, psbctl)
FetchContent_Declare(cli11
    GIT_REPOSITORY https://github.com/CLIUtils/CLI11.git
    GIT_TAG v2.4.2
)
set(CLI11_INSTALL OFF CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(cli11)

if(BUILD_DESKTOP_TUI OR (BUILD_FACTORY AND BUILD_FACTORY_TUI))
    # ftxui — C++ TUI library
    FetchContent_Declare(ftxui
        GIT_REPOSITORY https://github.com/ArthurSonzogni/FTXUI.git
        GIT_TAG v5.0.0
    )
    set(FTXUI_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
    set(FTXUI_BUILD_DOCS OFF CACHE BOOL "" FORCE)
    set(FTXUI_ENABLE_INSTALL OFF CACHE BOOL "" FORCE)
    FetchContent_MakeAvailable(ftxui)
endif()

# Catch2 — test framework
FetchContent_Declare(Catch2
    GIT_REPOSITORY https://github.com/catchorg/Catch2.git
    GIT_TAG v3.7.1
)
FetchContent_MakeAvailable(Catch2)

find_package(Threads REQUIRED)

# Jsoncpp — required by Psb::UiApi and Drogon. Provide the dependency explicitly
# so edge-appliance/headless/MinGW builds do not depend on a host package.
FetchContent_Declare(jsoncpp
    GIT_REPOSITORY https://github.com/open-source-parsers/jsoncpp.git
    GIT_TAG 1.9.6
)
set(JSONCPP_WITH_TESTS OFF CACHE BOOL "" FORCE)
set(JSONCPP_WITH_POST_BUILD_UNITTEST OFF CACHE BOOL "" FORCE)
set(JSONCPP_WITH_WARNING_AS_ERROR OFF CACHE BOOL "" FORCE)
set(JSONCPP_WITH_PKGCONFIG_SUPPORT OFF CACHE BOOL "" FORCE)
set(JSONCPP_WITH_CMAKE_PACKAGE OFF CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(jsoncpp)
set(JSONCPP_INCLUDE_DIRS "${jsoncpp_SOURCE_DIR}/include" CACHE PATH "" FORCE)
set(JSONCPP_LIBRARIES jsoncpp_static CACHE STRING "" FORCE)

# ZLIB — required by Psb::UiApi and Drogon. Use system package on
# native builds when available; fall back to FetchContent (e.g. MinGW cross-compile).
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

# SQLite3 — required by Psb::Store and Psb::UiApi.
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
    target_include_directories(sqlite3_static PUBLIC
        "$<BUILD_INTERFACE:${sqlite3_amalgamation_SOURCE_DIR}>"
    )
    target_compile_definitions(sqlite3_static PRIVATE
        SQLITE_THREADSAFE=1
        SQLITE_ENABLE_FTS5
    )
    if(UNIX AND NOT APPLE)
        target_link_libraries(sqlite3_static PRIVATE dl)
    endif()
    set_target_properties(sqlite3_static PROPERTIES POSITION_INDEPENDENT_CODE ON)
    add_library(SQLite3::SQLite3 ALIAS sqlite3_static)
endif()

if(BUILD_SERVICE AND NOT WIN32)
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

    # Drogon — production HTTP framework for psb-gateway.
    FetchContent_Declare(drogon
        GIT_REPOSITORY https://github.com/drogonframework/drogon.git
        GIT_TAG v1.9.11
    )
    set(_psb_saved_build_testing "${BUILD_TESTING}")
    set(BUILD_CTL OFF CACHE BOOL "" FORCE)
    set(BUILD_C-ARES OFF CACHE BOOL "" FORCE)
    set(BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
    set(BUILD_ORM OFF CACHE BOOL "" FORCE)
    set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
    set(BUILD_TESTING OFF CACHE BOOL "" FORCE)
    FetchContent_MakeAvailable(drogon)
    set(BUILD_TESTING "${_psb_saved_build_testing}" CACHE BOOL "" FORCE)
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

    if(BUILD_FACTORY_TUI)
        # PDF-Writer (PDFHummus) — pure C++/FreeType PDF generation with CJK OTF/TTF/TTC subsetting
        set(USE_BUNDLED TRUE CACHE BOOL "" FORCE)
        set(PDFHUMMUS_NO_DCT TRUE CACHE BOOL "" FORCE)
        set(PDFHUMMUS_NO_TIFF TRUE CACHE BOOL "" FORCE)
        set(PDFHUMMUS_NO_PNG TRUE CACHE BOOL "" FORCE)
        set(PDFHUMMUS_NO_OPENSSL TRUE CACHE BOOL "" FORCE)
        set(PDFHUMMUS_NO_BCRYPT TRUE CACHE BOOL "" FORCE)
        FetchContent_Declare(pdf_writer
            GIT_REPOSITORY https://github.com/galkahana/PDF-Writer.git
            GIT_TAG v4.9.2
        )
        FetchContent_MakeAvailable(pdf_writer)
    endif()
endif()

include(${CMAKE_SOURCE_DIR}/cmake/tool_version.cmake)
enable_testing()

add_subdirectory(libs/psb_core)
add_subdirectory(libs/psb_store)
add_subdirectory(libs/psb_calibration)
add_subdirectory(libs/psb_ui_api)

if(BUILD_FACTORY)
    add_subdirectory(factory)
endif()
if(BUILD_DESKTOP_TUI)
    add_subdirectory(desktop/psb_tui)
endif()
if(BUILD_DESKTOP_GUI)
    add_subdirectory(desktop/psb_desktop)
endif()
if(BUILD_SERVICE AND NOT WIN32)
    add_subdirectory(libs/psb_service_grpc)
    add_subdirectory(services/psb_gateway)
    add_subdirectory(services/psb_svc)
    add_subdirectory(services/psbctl)
endif()

# Tier 0 SDK install & 3-component CMake package export (`find_package(Psb 2.0)`)
if(BUILD_SDK_INSTALL AND NOT CMAKE_CROSSCOMPILING)
    include(CMakePackageConfigHelpers)

    install(TARGETS psb_sdk
        EXPORT PsbSdkTargets
        COMPONENT PsbSdk
        ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}"
        LIBRARY DESTINATION "${CMAKE_INSTALL_LIBDIR}"
        RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}"
    )

    install(TARGETS psb_core modbus tomlplusplus_tomlplusplus
        EXPORT PsbCoreTargets
        COMPONENT PsbSdk
        ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}"
        LIBRARY DESTINATION "${CMAKE_INSTALL_LIBDIR}"
        RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}"
    )

    set(_psb_store_export_targets
        psb_store_openmetrics
        psb_store
    )
    if(TARGET sqlite3_static)
        list(APPEND _psb_store_export_targets sqlite3_static)
    endif()

    install(TARGETS ${_psb_store_export_targets}
        EXPORT PsbStoreTargets
        COMPONENT PsbSdk
        ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}"
        LIBRARY DESTINATION "${CMAKE_INSTALL_LIBDIR}"
        RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}"
    )

    install(DIRECTORY
        "${CMAKE_CURRENT_SOURCE_DIR}/libs/psb_core/include/psb"
        DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}"
        COMPONENT PsbSdk
    )

    set(PSB_CORE_PUBLIC_HEADERS
        "${CMAKE_CURRENT_SOURCE_DIR}/libs/psb_core/board_catalog.h"
        "${CMAKE_CURRENT_SOURCE_DIR}/libs/psb_core/board_runtime.h"
        "${CMAKE_CURRENT_SOURCE_DIR}/libs/psb_core/bus_scanner.h"
        "${CMAKE_CURRENT_SOURCE_DIR}/libs/psb_core/bus_scheduler.h"
        "${CMAKE_CURRENT_SOURCE_DIR}/libs/psb_core/channel_policy.h"
        "${CMAKE_CURRENT_SOURCE_DIR}/libs/psb_core/message_log.h"
        "${CMAKE_CURRENT_SOURCE_DIR}/libs/psb_core/operator_auth.h"
        "${CMAKE_CURRENT_SOURCE_DIR}/libs/psb_core/platform_paths.h"
        "${CMAKE_CURRENT_SOURCE_DIR}/libs/psb_core/psb_board_session.h"
        "${CMAKE_CURRENT_SOURCE_DIR}/libs/psb_core/psb_modbus_client.h"
        "${CMAKE_CURRENT_SOURCE_DIR}/libs/psb_core/psb_serial_bus.h"
        "${CMAKE_CURRENT_SOURCE_DIR}/libs/psb_core/register_map.h"
        "${CMAKE_CURRENT_SOURCE_DIR}/libs/psb_core/service_api.h"
        "${CMAKE_CURRENT_SOURCE_DIR}/libs/psb_core/service_audit.h"
        "${CMAKE_CURRENT_SOURCE_DIR}/libs/psb_core/service_command.h"
        "${CMAKE_CURRENT_SOURCE_DIR}/libs/psb_core/service_commands.h"
        "${CMAKE_CURRENT_SOURCE_DIR}/libs/psb_core/service_config.h"
        "${CMAKE_CURRENT_SOURCE_DIR}/libs/psb_core/service_core.h"
        "${CMAKE_CURRENT_SOURCE_DIR}/libs/psb_core/service_event.h"
        "${CMAKE_CURRENT_SOURCE_DIR}/libs/psb_core/service_policy.h"
        "${CMAKE_CURRENT_SOURCE_DIR}/libs/psb_core/service_runtime.h"
        "${CMAKE_CURRENT_SOURCE_DIR}/libs/psb_core/service_snapshot.h"
        "${CMAKE_CURRENT_SOURCE_DIR}/libs/psb_core/service_topology.h"
        "${CMAKE_CURRENT_SOURCE_DIR}/libs/psb_core/topology_config.h"
        "${CMAKE_CURRENT_SOURCE_DIR}/libs/psb_core/topology_rules.h"
        "${CMAKE_CURRENT_SOURCE_DIR}/libs/psb_core/types.h"
        "${CMAKE_CURRENT_SOURCE_DIR}/libs/psb_core/write_lease.h"
    )
    set(PSB_STORE_PUBLIC_HEADERS
        "${CMAKE_CURRENT_SOURCE_DIR}/libs/psb_store/influx_push_sink.h"
        "${CMAKE_CURRENT_SOURCE_DIR}/libs/psb_store/openmetrics_format.h"
        "${CMAKE_CURRENT_SOURCE_DIR}/libs/psb_store/store_runtime_attachment.h"
        "${CMAKE_CURRENT_SOURCE_DIR}/libs/psb_store/telemetry_store.h"
    )
    install(FILES
        ${PSB_CORE_PUBLIC_HEADERS}
        ${PSB_STORE_PUBLIC_HEADERS}
        DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}/psb"
        COMPONENT PsbSdk
    )

    install(DIRECTORY
        "${PSB_FIRMWARE_INCLUDE_DIR}/reg_store"
        "${PSB_FIRMWARE_INCLUDE_DIR}/env_monitor"
        "${PSB_FIRMWARE_INCLUDE_DIR}/dt-bindings"
        DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}/psb/firmware"
        COMPONENT PsbSdk
    )

    install(EXPORT PsbSdkTargets
        FILE PsbSdkTargets.cmake
        NAMESPACE Psb::
        DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/Psb"
        COMPONENT PsbSdk
    )
    install(EXPORT PsbCoreTargets
        FILE PsbCoreTargets.cmake
        NAMESPACE Psb::
        DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/Psb"
        COMPONENT PsbSdk
    )
    install(EXPORT PsbStoreTargets
        FILE PsbStoreTargets.cmake
        NAMESPACE Psb::
        DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/Psb"
        COMPONENT PsbSdk
    )

    configure_package_config_file(
        "${CMAKE_CURRENT_SOURCE_DIR}/cmake/PsbConfig.cmake.in"
        "${CMAKE_CURRENT_BINARY_DIR}/PsbConfig.cmake"
        INSTALL_DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/Psb"
    )

    write_basic_package_version_file(
        "${CMAKE_CURRENT_BINARY_DIR}/PsbConfigVersion.cmake"
        VERSION 2.0.0
        COMPATIBILITY SameMajorVersion
    )

    install(FILES
        "${CMAKE_CURRENT_BINARY_DIR}/PsbConfig.cmake"
        "${CMAKE_CURRENT_BINARY_DIR}/PsbConfigVersion.cmake"
        DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/Psb"
        COMPONENT PsbSdk
    )

    if(BUILD_TESTING)
        add_test(
            NAME psb_sdk_consumer_test
            COMMAND "${CMAKE_COMMAND}"
                "-DHOST_BINARY_DIR=${CMAKE_BINARY_DIR}"
                "-DCONSUMER_SRC_DIR=${CMAKE_CURRENT_SOURCE_DIR}/tests/sdk_consumer"
                "-DTEST_WORK_DIR=${CMAKE_BINARY_DIR}/sdk_install_test"
                "-DGENERATOR=${CMAKE_GENERATOR}"
                "-DCMAKE_BUILD_TYPE=${CMAKE_BUILD_TYPE}"
                "-DCMAKE_C_COMPILER=${CMAKE_C_COMPILER}"
                "-DCMAKE_CXX_COMPILER=${CMAKE_CXX_COMPILER}"
                -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/sdk_consumer/run_sdk_consumer_test.cmake"
        )
    endif()
endif()
