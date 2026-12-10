# Copyright (c) 2026 Jianwei
# SPDX-License-Identifier: Apache-2.0

add_library(psb_gateway_core STATIC
    gateway_config.cpp
    gateway_event_relay.cpp
    gateway_server.cpp
    grpc_ui_backend.cpp
)

target_include_directories(psb_gateway_core
    PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}
    PUBLIC ${JSONCPP_INCLUDE_DIRS}
)

# Strict Tier 3 HTTP Gateway isolation: links Psb::Core + Psb::UiApi +
# Psb::ServiceGrpcClient + Drogon only (zero SQLite / TelemetryStore / direct serial).
target_link_libraries(psb_gateway_core
    PUBLIC Psb::Core
    PUBLIC Psb::UiApi
    PUBLIC Psb::ServiceGrpcClient
    PUBLIC tomlplusplus::tomlplusplus
    PUBLIC Drogon::Drogon
    PUBLIC jsoncpp_static
)

target_compile_features(psb_gateway_core PUBLIC cxx_std_17)
target_compile_options(psb_gateway_core PRIVATE -Wall -Wextra)

add_subdirectory(tests)

add_executable(psb-gateway main.cpp)
tool_version(psb-gateway)
target_link_libraries(psb-gateway PRIVATE psb_gateway_core CLI11::CLI11)
target_compile_features(psb-gateway PRIVATE cxx_std_17)
target_compile_options(psb-gateway PRIVATE -Wall -Wextra)
set_target_properties(psb-gateway PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_SOURCE_DIR}/bin"
)
