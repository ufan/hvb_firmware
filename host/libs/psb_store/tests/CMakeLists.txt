# Copyright (c) 2026 Jianwei
# SPDX-License-Identifier: Apache-2.0

add_executable(psb_store_tests
    test_psb_store.cpp
)

target_include_directories(psb_store_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}/..
)

target_link_libraries(psb_store_tests PRIVATE
    Psb::Store
    SQLite3::SQLite3
    Catch2::Catch2WithMain
)

target_compile_features(psb_store_tests PRIVATE cxx_std_17)
target_compile_options(psb_store_tests PRIVATE -Wall -Wextra)
add_test(NAME psb_store_tests COMMAND psb_store_tests)
