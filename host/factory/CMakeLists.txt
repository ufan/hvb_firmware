# Copyright (c) 2026 Jianwei
# SPDX-License-Identifier: Apache-2.0

add_executable(psb-factory
    main.cpp
    factory_dispatch.cpp
    cli_verbs.cpp
    FactorySession.cpp
    FactoryCommands.cpp
)
tool_version(psb-factory)

# Tier 1 psb-factory is the SOLE tier allowed to link Psb::Calibration.
target_link_libraries(psb-factory
    PRIVATE Psb::Calibration
    PRIVATE Psb::Core
    PRIVATE CLI11::CLI11
    PRIVATE cli::cli
)

target_compile_features(psb-factory PRIVATE cxx_std_17)
target_compile_options(psb-factory PRIVATE -Wall -Wextra)

if(WIN32 OR MINGW)
    target_link_options(psb-factory PRIVATE -static-libgcc -static-libstdc++ -static)
endif()

set_target_properties(psb-factory PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_SOURCE_DIR}/bin"
)

if(BUILD_TESTING AND NOT CMAKE_CROSSCOMPILING)
    add_subdirectory(tests)
endif()

if(BUILD_FACTORY_TUI)
    add_subdirectory(psb_calib)
endif()
