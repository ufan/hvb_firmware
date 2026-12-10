# Copyright (c) 2026 Jianwei
# SPDX-License-Identifier: Apache-2.0

add_executable(psb_gateway_tests
    test_gateway_config.cpp
    test_gateway_server.cpp
)

target_link_libraries(psb_gateway_tests PRIVATE
    psb_gateway_core
    Psb::ServiceGrpc
    Psb::Store
    Catch2::Catch2WithMain
)

target_compile_features(psb_gateway_tests PRIVATE cxx_std_17)
target_compile_options(psb_gateway_tests PRIVATE -Wall -Wextra)
add_test(NAME psb_gateway_tests COMMAND psb_gateway_tests)

if(UNIX)
    add_executable(psb_daemon_lifecycle_tests
        test_daemon_lifecycle.cpp
    )
    target_link_libraries(psb_daemon_lifecycle_tests PRIVATE
        Psb::Core
        Catch2::Catch2WithMain
    )
    target_compile_definitions(psb_daemon_lifecycle_tests PRIVATE
        PSB_SVC_BIN="$<TARGET_FILE:psb-svc>"
        PSB_GATEWAY_BIN="$<TARGET_FILE:psb-gateway>"
    )
    target_compile_features(psb_daemon_lifecycle_tests PRIVATE cxx_std_17)
    target_compile_options(psb_daemon_lifecycle_tests PRIVATE -Wall -Wextra)
    add_test(NAME psb_daemon_lifecycle_tests COMMAND psb_daemon_lifecycle_tests)
endif()
