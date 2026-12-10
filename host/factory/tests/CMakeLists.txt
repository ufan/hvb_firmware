# Copyright (c) 2026 Jianwei
# SPDX-License-Identifier: Apache-2.0

add_executable(psb_factory_tests
    test_psb_factory.cpp
    "${CMAKE_CURRENT_SOURCE_DIR}/../factory_dispatch.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/../cli_verbs.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/../FactorySession.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/../FactoryCommands.cpp"
    "${CMAKE_SOURCE_DIR}/libs/psb_core/tests/virtual_board.cpp"
)
tool_version(psb_factory_tests)

target_include_directories(psb_factory_tests PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/.."
    "${CMAKE_SOURCE_DIR}/libs/psb_core/tests"
    "${MODBUSLIB_INCLUDE_DIR}"
)

target_link_libraries(psb_factory_tests PRIVATE
    Psb::Calibration
    Psb::Core
    CLI11::CLI11
    cli::cli
    Catch2::Catch2WithMain
)

target_compile_features(psb_factory_tests PRIVATE cxx_std_17)
target_compile_options(psb_factory_tests PRIVATE -Wall -Wextra)
add_test(NAME psb_factory_tests COMMAND psb_factory_tests)
