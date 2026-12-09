# Copyright (c) 2026 Jianwei
# SPDX-License-Identifier: Apache-2.0

add_library(psb_monitor_core STATIC
    monitor_config.cpp
    monitor_backend.cpp
    telemetry_store.cpp
    influx_push_sink.cpp
    monitor_http_server.cpp
)

target_include_directories(psb_monitor_core
    PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}
    PUBLIC ${JSONCPP_INCLUDE_DIRS}
)

target_link_libraries(psb_monitor_core
    PUBLIC psb_service_core
    PUBLIC psb_modbus_core
    PUBLIC Drogon::Drogon
    PUBLIC jsoncpp_static
    PUBLIC tomlplusplus::tomlplusplus
    PUBLIC SQLite3::SQLite3
    PUBLIC ZLIB::ZLIB
    PUBLIC Threads::Threads
)

target_compile_features(psb_monitor_core PUBLIC cxx_std_17)
target_compile_options(psb_monitor_core PRIVATE -Wall -Wextra)

if(NOT CMAKE_CROSSCOMPILING)
    add_subdirectory(tests)
endif()

add_executable(psb-monitor main.cpp)
tool_version(psb-monitor)
target_link_libraries(psb-monitor PRIVATE psb_monitor_core CLI11::CLI11)
target_compile_features(psb-monitor PRIVATE cxx_std_17)
target_compile_options(psb-monitor PRIVATE -Wall -Wextra)
if(MINGW)
    target_link_options(psb-monitor PRIVATE -static -static-libgcc -static-libstdc++)
    target_link_libraries(psb-monitor PRIVATE ws2_32 crypt32 rpcrt4 iphlpapi bcrypt)
endif()
set_target_properties(psb-monitor PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_SOURCE_DIR}/bin"
)
