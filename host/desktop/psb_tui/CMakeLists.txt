# Copyright (c) 2026 Jianwei
# SPDX-License-Identifier: Apache-2.0

add_executable(psb-tui main.cpp)
tool_version(psb-tui)

target_link_libraries(psb-tui
    PRIVATE Psb::Core
    PRIVATE ftxui::screen
    PRIVATE ftxui::dom
    PRIVATE ftxui::component
    PRIVATE CLI11::CLI11
)

target_compile_features(psb-tui PRIVATE cxx_std_17)
target_compile_options(psb-tui PRIVATE -Wall -Wextra)

if(WIN32 OR MINGW)
    target_link_options(psb-tui PRIVATE -static-libgcc -static-libstdc++ -static)
endif()

set_target_properties(psb-tui PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_SOURCE_DIR}/bin"
)

if(WIN32 OR MINGW)
    add_custom_command(TARGET psb-tui POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "$<TARGET_FILE:psb-tui>"
            "${CMAKE_SOURCE_DIR}/bin/psb_demo_tui${CMAKE_EXECUTABLE_SUFFIX}"
        COMMENT "Creating compatibility copy psb_demo_tui${CMAKE_EXECUTABLE_SUFFIX}"
    )
else()
    add_custom_command(TARGET psb-tui POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E create_symlink
            psb-tui
            "${CMAKE_SOURCE_DIR}/bin/psb_demo_tui"
        COMMENT "Creating compatibility symlink psb_demo_tui -> psb-tui"
    )
endif()

add_custom_target(psb_demo_tui DEPENDS psb-tui)

if(BUILD_TESTING AND NOT CMAKE_CROSSCOMPILING)
    add_subdirectory(tests)
endif()
