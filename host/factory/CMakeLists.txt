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

if(WIN32 OR MINGW)
    add_custom_command(TARGET psb-factory POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "$<TARGET_FILE:psb-factory>"
            "${CMAKE_SOURCE_DIR}/bin/psb_demo_cli${CMAKE_EXECUTABLE_SUFFIX}"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "$<TARGET_FILE:psb-factory>"
            "${CMAKE_SOURCE_DIR}/bin/psb_factory_tui${CMAKE_EXECUTABLE_SUFFIX}"
        COMMENT "Creating compatibility copies psb_demo_cli${CMAKE_EXECUTABLE_SUFFIX} and psb_factory_tui${CMAKE_EXECUTABLE_SUFFIX}"
    )
else()
    add_custom_command(TARGET psb-factory POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E create_symlink
            psb-factory
            "${CMAKE_SOURCE_DIR}/bin/psb_demo_cli"
        COMMAND "${CMAKE_COMMAND}" -E create_symlink
            psb-factory
            "${CMAKE_SOURCE_DIR}/bin/psb_factory_tui"
        COMMENT "Creating compatibility symlinks psb_demo_cli and psb_factory_tui -> psb-factory"
    )
endif()

add_custom_target(psb_demo_cli DEPENDS psb-factory)
add_custom_target(psb_factory_tui DEPENDS psb-factory)

if(BUILD_TESTING AND NOT CMAKE_CROSSCOMPILING)
    add_subdirectory(tests)
endif()
