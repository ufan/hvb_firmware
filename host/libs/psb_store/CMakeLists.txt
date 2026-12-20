# Copyright (c) 2026 Jianwei
# SPDX-License-Identifier: Apache-2.0

find_package(Threads REQUIRED)

if(NOT TARGET SQLite3::SQLite3)
    find_package(SQLite3 QUIET)
    if(SQLite3_FOUND AND NOT TARGET SQLite3::SQLite3 AND TARGET SQLite::SQLite3)
        add_library(SQLite3::SQLite3 ALIAS SQLite::SQLite3)
    endif()
    if(NOT TARGET SQLite3::SQLite3)
        message(FATAL_ERROR "SQLite3::SQLite3 target is required by Psb::Store")
    endif()
endif()

add_library(psb_store_openmetrics STATIC
    openmetrics_format.cpp
)

target_include_directories(psb_store_openmetrics
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}>
        $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
        $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}/psb>
)

target_link_libraries(psb_store_openmetrics
    PUBLIC Psb::Core
)

target_compile_features(psb_store_openmetrics PUBLIC cxx_std_17)
target_compile_options(psb_store_openmetrics PRIVATE -Wall -Wextra)
set_target_properties(psb_store_openmetrics PROPERTIES
    EXPORT_NAME StoreOpenMetrics
    POSITION_INDEPENDENT_CODE ON
)

add_library(Psb::StoreOpenMetrics ALIAS psb_store_openmetrics)

add_library(psb_store STATIC
    telemetry_store.cpp
    telemetry_store_queries.cpp
    telemetry_store_maintenance.cpp
    influx_push_sink.cpp
    store_runtime_attachment.cpp
)

target_include_directories(psb_store
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}>
        $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
        $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}/psb>
)

target_link_libraries(psb_store
    PUBLIC Psb::StoreOpenMetrics
    PUBLIC Psb::Core
    PRIVATE SQLite3::SQLite3
    PUBLIC Threads::Threads
)

if(WIN32)
    target_link_libraries(psb_store PRIVATE ws2_32)
endif()

target_compile_features(psb_store PUBLIC cxx_std_17)
target_compile_options(psb_store PRIVATE -Wall -Wextra)
set_target_properties(psb_store PROPERTIES
    EXPORT_NAME Store
    POSITION_INDEPENDENT_CODE ON
)

add_library(Psb::Store ALIAS psb_store)

if(BUILD_TESTING AND NOT CMAKE_CROSSCOMPILING)
    add_subdirectory(tests)
endif()
