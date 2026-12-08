# Copyright (c) 2026 Jianwei
# SPDX-License-Identifier: Apache-2.0

add_executable(psb_monitor_tests
    test_psb_monitor.cpp
)

target_link_libraries(psb_monitor_tests PRIVATE
    psb_monitor_core
    Catch2::Catch2WithMain
)

target_compile_features(psb_monitor_tests PRIVATE cxx_std_17)
target_compile_options(psb_monitor_tests PRIVATE -Wall -Wextra)
add_test(NAME psb_monitor_tests COMMAND psb_monitor_tests)
