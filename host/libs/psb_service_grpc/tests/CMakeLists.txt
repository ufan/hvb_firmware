# Copyright (c) 2026 Jianwei
# SPDX-License-Identifier: Apache-2.0

add_executable(psb_grpc_test_daemon
    test_grpc_daemon.cpp
)

target_link_libraries(psb_grpc_test_daemon PRIVATE
    psb_service_grpc
)

target_compile_features(psb_grpc_test_daemon PRIVATE cxx_std_17)
target_compile_options(psb_grpc_test_daemon PRIVATE -Wall -Wextra)

add_executable(psb_service_grpc_tests
    test_grpc_server.cpp
)

add_dependencies(psb_service_grpc_tests psb_grpc_test_daemon)

target_compile_definitions(psb_service_grpc_tests PRIVATE
    PSB_GRPC_TEST_DAEMON_PATH="$<TARGET_FILE:psb_grpc_test_daemon>"
)

target_link_libraries(psb_service_grpc_tests PRIVATE
    psb_service_grpc
    Catch2::Catch2WithMain
)

target_compile_features(psb_service_grpc_tests PRIVATE cxx_std_17)
target_compile_options(psb_service_grpc_tests PRIVATE -Wall -Wextra)
add_test(NAME psb_service_grpc_tests COMMAND psb_service_grpc_tests)
