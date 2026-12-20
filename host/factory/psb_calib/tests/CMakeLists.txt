# Copyright (c) 2026 Jianwei
# SPDX-License-Identifier: Apache-2.0

add_executable(psb_calib_tests
    test_psb_calib.cpp
)

target_include_directories(psb_calib_tests PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/.."
)

set(_psb_test_font_dir "${CMAKE_SOURCE_DIR}/bin/fonts")
if(PSB_DEPS_CACHE_DIR AND EXISTS "${PSB_DEPS_CACHE_DIR}/fonts/noto-sans-sc/NotoSansSC-Regular.otf")
    set(_psb_test_font_dir "${PSB_DEPS_CACHE_DIR}/fonts/noto-sans-sc")
endif()

target_compile_definitions(psb_calib_tests PRIVATE
    PSB_TEST_FONTS_DIR="${_psb_test_font_dir}"
)

target_link_libraries(psb_calib_tests PRIVATE
    psb_calib_lib
    Catch2::Catch2WithMain
)

target_compile_features(psb_calib_tests PRIVATE cxx_std_17)
target_compile_options(psb_calib_tests PRIVATE -Wall -Wextra)

add_test(NAME psb_calib_tests COMMAND psb_calib_tests)
