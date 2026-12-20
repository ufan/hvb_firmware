# Copyright (c) 2026 Jianwei
# SPDX-License-Identifier: Apache-2.0

add_library(psb_calib_lib STATIC
    cal_station_config.cpp
    batch_ledger.cpp
    cal_report_exporter.cpp
    cal_run_assembly.cpp
    headless_runner.cpp
    wizard_workers.cpp
    wizard_app.cpp
)

target_include_directories(psb_calib_lib
    PUBLIC $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}>
)

# Tier 1 psb-calib (alongside psb-factory) is exclusively permitted to link Psb::Calibration.
target_link_libraries(psb_calib_lib
    PUBLIC Psb::Calibration
    PUBLIC Psb::Core
    PUBLIC ftxui::screen
    PUBLIC ftxui::dom
    PUBLIC ftxui::component
    PUBLIC tomlplusplus::tomlplusplus
    PUBLIC PDFHummus::PDFWriter
    PRIVATE jsoncpp_static
)

target_compile_features(psb_calib_lib PUBLIC cxx_std_17)
target_compile_options(psb_calib_lib PRIVATE -Wall -Wextra)

add_executable(psb-calib
    main.cpp
)
tool_version(psb-calib)

target_link_libraries(psb-calib
    PRIVATE psb_calib_lib
    PRIVATE CLI11::CLI11
)

target_compile_features(psb-calib PRIVATE cxx_std_17)
target_compile_options(psb-calib PRIVATE -Wall -Wextra)

if(WIN32 OR MINGW)
    target_link_options(psb-calib PRIVATE -static-libgcc -static-libstdc++ -static)
endif()

set_target_properties(psb-calib PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_SOURCE_DIR}/bin"
)

# Generate third-party notices and stage Option B SIL OFL CJK fonts (when present
# in the offline dependency cache) alongside the psb-calib binary under host/bin/fonts/.
set(_psb_calib_notices_file "${CMAKE_CURRENT_BINARY_DIR}/THIRD_PARTY_NOTICES.txt")
file(WRITE "${_psb_calib_notices_file}"
"psb-calib Third-Party Software & Font Notices\n"
"===========================================\n\n"
"1. PDF-Writer (PDFHummus v4.9.2)\n"
"   Copyright 2011 Gal Kahana PDFWriter\n"
"   License: Apache License, Version 2.0\n"
"   Source: https://github.com/galkahana/PDF-Writer\n\n"
"2. FreeType (bundled inside PDF-Writer)\n"
"   License: FreeType Project License (FTL) / BSD-style\n"
"   Source: https://freetype.org/\n\n"
"3. Noto Sans CJK SC (Regular & Bold OpenType OTF)\n"
"   Copyright 2014-2022 Adobe & Google (Noto Sans CJK)\n"
"   License: SIL Open Font License, Version 1.1 (see OFL-LICENSE.txt)\n"
)

set(_psb_cached_fonts_dir "")
if(PSB_DEPS_CACHE_DIR AND EXISTS "${PSB_DEPS_CACHE_DIR}/fonts/noto-sans-sc/NotoSansSC-Regular.otf")
    set(_psb_cached_fonts_dir "${PSB_DEPS_CACHE_DIR}/fonts/noto-sans-sc")
endif()

if(_psb_cached_fonts_dir)
    add_custom_command(TARGET psb-calib POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${CMAKE_SOURCE_DIR}/bin/fonts"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "${_psb_cached_fonts_dir}/NotoSansSC-Regular.otf"
            "${_psb_cached_fonts_dir}/NotoSansSC-Bold.otf"
            "${_psb_cached_fonts_dir}/OFL-LICENSE.txt"
            "${_psb_calib_notices_file}"
            "${CMAKE_SOURCE_DIR}/bin/fonts/"
        COMMENT "Staging Option B SIL OFL NotoSansSC fonts into host/bin/fonts"
        VERBATIM
    )
endif()

if(BUILD_TESTING AND NOT CMAKE_CROSSCOMPILING)
    add_subdirectory(tests)
endif()
