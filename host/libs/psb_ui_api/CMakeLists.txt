# Copyright (c) 2026 Jianwei
# SPDX-License-Identifier: Apache-2.0

find_package(Threads REQUIRED)

add_library(psb_ui_api STATIC
    asset_decompress.cpp
    ui_json.cpp
    ui_dispatcher.cpp
)

target_include_directories(psb_ui_api
    PUBLIC $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}>
)

target_link_libraries(psb_ui_api
    PUBLIC Psb::Core
    PUBLIC Psb::StoreOpenMetrics
    PUBLIC jsoncpp_static
    PUBLIC ZLIB::ZLIB
    PUBLIC Threads::Threads
)

target_compile_features(psb_ui_api PUBLIC cxx_std_17)
target_compile_options(psb_ui_api PRIVATE -Wall -Wextra)

add_library(Psb::UiApi ALIAS psb_ui_api)

add_library(psb_ui_in_process STATIC
    in_process_ui_backend.cpp
)

target_link_libraries(psb_ui_in_process
    PUBLIC Psb::UiApi
    PUBLIC Psb::Store
)

target_compile_features(psb_ui_in_process PUBLIC cxx_std_17)
target_compile_options(psb_ui_in_process PRIVATE -Wall -Wextra)

add_library(Psb::UiInProcess ALIAS psb_ui_in_process)

if(BUILD_TESTING AND NOT CMAKE_CROSSCOMPILING)
    add_subdirectory(tests)
endif()
