# Copyright (c) 2026 Jianwei
# SPDX-License-Identifier: Apache-2.0

set(PSB_DESKTOP_SOURCES
    main.cpp
    desktop_bridge.cpp
)

if(MINGW OR WIN32)
    list(APPEND PSB_DESKTOP_SOURCES
        psb_webview_win32.cpp
        win32/WebView2LoaderStatic.cpp
    )
elseif(UNIX AND NOT APPLE)
    list(APPEND PSB_DESKTOP_SOURCES
        psb_webview_gtk.cpp
    )
else()
    message(FATAL_ERROR "psb-desktop is currently supported on Linux (WebKit2GTK) and Windows/MinGW (WebView2)")
endif()

add_executable(psb-desktop ${PSB_DESKTOP_SOURCES})
tool_version(psb-desktop)

target_link_libraries(psb-desktop
    PRIVATE Psb::UiInProcess
    PRIVATE Psb::UiApi
    PRIVATE Psb::Store
    PRIVATE Psb::Core
    PRIVATE CLI11::CLI11
)

target_compile_features(psb-desktop PRIVATE cxx_std_17)
target_compile_options(psb-desktop PRIVATE -Wall -Wextra)

set_target_properties(psb-desktop PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_SOURCE_DIR}/bin"
)

if(MINGW OR WIN32)
    target_include_directories(psb-desktop PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
    target_link_libraries(psb-desktop PRIVATE
        ole32
        oleaut32
        uuid
        shell32
        shlwapi
        version
        advapi32
        user32
        gdi32
    )
    target_link_options(psb-desktop PRIVATE -mwindows -static -static-libgcc -static-libstdc++)
elseif(UNIX AND NOT APPLE)
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(PSB_WEBKIT2GTK QUIET IMPORTED_TARGET webkit2gtk-4.1)

    if(NOT PSB_WEBKIT2GTK_FOUND)
        set(_psb_webkit_sysroot "")
        if(PSB_DEPS_CACHE_DIR AND EXISTS "${PSB_DEPS_CACHE_DIR}/webkit2gtk-ubuntu2404/usr/lib/x86_64-linux-gnu/pkgconfig/webkit2gtk-4.1.pc")
            set(_psb_webkit_sysroot "${PSB_DEPS_CACHE_DIR}/webkit2gtk-ubuntu2404")
        elseif(EXISTS "${CMAKE_SOURCE_DIR}/../../.cache/psb-deps/webkit2gtk-ubuntu2404/usr/lib/x86_64-linux-gnu/pkgconfig/webkit2gtk-4.1.pc")
            get_filename_component(_psb_webkit_sysroot "${CMAKE_SOURCE_DIR}/../../.cache/psb-deps/webkit2gtk-ubuntu2404" ABSOLUTE)
        endif()

        if(_psb_webkit_sysroot)
            message(STATUS "psb-desktop: using cached webkit2gtk-4.1 sysroot at ${_psb_webkit_sysroot}")
            set(_saved_pkg_config_path "$ENV{PKG_CONFIG_PATH}")
            if(_saved_pkg_config_path)
                set(ENV{PKG_CONFIG_PATH} "${_psb_webkit_sysroot}/usr/lib/x86_64-linux-gnu/pkgconfig:${_saved_pkg_config_path}")
            else()
                set(ENV{PKG_CONFIG_PATH} "${_psb_webkit_sysroot}/usr/lib/x86_64-linux-gnu/pkgconfig")
            endif()
            pkg_check_modules(PSB_WEBKIT2GTK REQUIRED IMPORTED_TARGET webkit2gtk-4.1)
            set(ENV{PKG_CONFIG_PATH} "${_saved_pkg_config_path}")
        else()
            message(FATAL_ERROR
                "webkit2gtk-4.1 was not found via pkg-config and no cached sysroot exists at "
                "${PSB_DEPS_CACHE_DIR}/webkit2gtk-ubuntu2404. Install libwebkit2gtk-4.1-dev or configure "
                "-DBUILD_DESKTOP_GUI=OFF.")
        endif()
    endif()

    target_include_directories(psb-desktop SYSTEM PRIVATE ${PSB_WEBKIT2GTK_INCLUDE_DIRS})
    target_link_libraries(psb-desktop PRIVATE PkgConfig::PSB_WEBKIT2GTK)

    if(BUILD_TESTING AND NOT CMAKE_CROSSCOMPILING)
        find_program(XVFB_RUN_EXECUTABLE xvfb-run)
        if(XVFB_RUN_EXECUTABLE)
            add_test(
                NAME psb_desktop_self_test
                COMMAND "${XVFB_RUN_EXECUTABLE}" -a $<TARGET_FILE:psb-desktop> --ephemeral --self-test
            )
        else()
            message(STATUS "psb-desktop: xvfb-run not found; skipping psb_desktop_self_test registration")
        endif()
    endif()
endif()
