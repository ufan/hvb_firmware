# Copyright (c) 2026 Jianwei
# SPDX-License-Identifier: Apache-2.0

add_executable(psbctl_tests
    test_json_output.cpp
)

target_link_libraries(psbctl_tests PRIVATE
    psbctl_json
    Catch2::Catch2WithMain
)

target_compile_features(psbctl_tests PRIVATE cxx_std_17)
target_compile_options(psbctl_tests PRIVATE -Wall -Wextra)
add_test(NAME psbctl_tests COMMAND psbctl_tests)
