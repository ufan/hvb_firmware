# Copyright (c) 2026 Jianwei
# SPDX-License-Identifier: Apache-2.0

add_executable(psb_cal_tests
    test_psb_cal.cpp
)

target_include_directories(psb_cal_tests PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/.."
)

set(_psb_test_font_dir "${CMAKE_SOURCE_DIR}/bin/fonts")
if(PSB_DEPS_CACHE_DIR AND EXISTS "${PSB_DEPS_CACHE_DIR}/fonts/noto-sans-sc/NotoSansSC-Regular.otf")
    set(_psb_test_font_dir "${PSB_DEPS_CACHE_DIR}/fonts/noto-sans-sc")
endif()

target_compile_definitions(psb_cal_tests PRIVATE
    PSB_TEST_FONTS_DIR="${_psb_test_font_dir}"
)

target_link_libraries(psb_cal_tests PRIVATE
    psb_cal_lib
    Catch2::Catch2WithMain
)

target_compile_features(psb_cal_tests PRIVATE cxx_std_17)
target_compile_options(psb_cal_tests PRIVATE -Wall -Wextra)

add_test(NAME psb_cal_tests COMMAND psb_cal_tests)
