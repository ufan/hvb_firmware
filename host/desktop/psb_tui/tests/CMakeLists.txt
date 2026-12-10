# Copyright (c) 2026 Jianwei
# SPDX-License-Identifier: Apache-2.0

add_executable(psb_tui_tests
    test_tui_format.cpp
    test_tui_policy.cpp
    test_tui_modbus_settings.cpp
    test_tui_widgets.cpp
    test_wizard_scan.cpp
)

target_include_directories(psb_tui_tests PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/.."
)

target_link_libraries(psb_tui_tests PRIVATE
    Psb::Core
    ftxui::screen
    ftxui::dom
    ftxui::component
    Catch2::Catch2WithMain
)

target_compile_features(psb_tui_tests PRIVATE cxx_std_17)
target_compile_options(psb_tui_tests PRIVATE -Wall -Wextra)
add_test(NAME psb_tui_tests COMMAND psb_tui_tests)
