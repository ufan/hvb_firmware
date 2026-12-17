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

if(BUILD_TESTING AND NOT CMAKE_CROSSCOMPILING)
    add_subdirectory(tests)
endif()
