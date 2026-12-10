# Copyright (c) 2026 Jianwei
# SPDX-License-Identifier: Apache-2.0

add_executable(psb-svc
    main.cpp
)

tool_version(psb-svc)

target_link_libraries(psb-svc PRIVATE
    Psb::Core
    Psb::Store
    Psb::ServiceGrpc
    CLI11::CLI11
)

target_compile_features(psb-svc PRIVATE cxx_std_17)
target_compile_options(psb-svc PRIVATE -Wall -Wextra)

set_target_properties(psb-svc PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_SOURCE_DIR}/bin"
)
