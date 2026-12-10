# Copyright (c) 2026 Jianwei
# SPDX-License-Identifier: Apache-2.0

add_library(psbctl_json STATIC
    json_output.cpp
)

target_link_libraries(psbctl_json PUBLIC
    Psb::ServiceGrpcClient
    jsoncpp_static
)

target_include_directories(psbctl_json PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${JSONCPP_INCLUDE_DIRS}
)

target_compile_features(psbctl_json PUBLIC cxx_std_17)
target_compile_options(psbctl_json PRIVATE -Wall -Wextra)

add_executable(psbctl
    main.cpp
)

tool_version(psbctl)

target_link_libraries(psbctl PRIVATE
    psbctl_json
    Psb::ServiceGrpcClient
    jsoncpp_static
    CLI11::CLI11
)

target_compile_features(psbctl PRIVATE cxx_std_17)
target_compile_options(psbctl PRIVATE -Wall -Wextra)

set_target_properties(psbctl PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_SOURCE_DIR}/bin"
)

add_subdirectory(tests)
