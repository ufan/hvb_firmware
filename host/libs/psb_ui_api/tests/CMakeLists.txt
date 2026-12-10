# Copyright (c) 2026 Jianwei
# SPDX-License-Identifier: Apache-2.0

add_executable(psb_ui_api_tests
    test_psb_ui_api.cpp
)

target_link_libraries(psb_ui_api_tests PRIVATE
    Psb::UiInProcess
    Catch2::Catch2WithMain
)

target_compile_features(psb_ui_api_tests PRIVATE cxx_std_17)
target_compile_options(psb_ui_api_tests PRIVATE -Wall -Wextra)
add_test(NAME psb_ui_api_tests COMMAND psb_ui_api_tests)
