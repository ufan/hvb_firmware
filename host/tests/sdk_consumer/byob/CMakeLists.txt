# Copyright (c) 2026 Jianwei
# SPDX-License-Identifier: Apache-2.0
cmake_minimum_required(VERSION 3.21)
project(psb_byob_consumer LANGUAGES C CXX)

find_package(Psb 2.0 COMPONENTS Sdk Core REQUIRED)

# Prefer real system stephane/libmodbus if installed; fall back to a minimal
# shared mock libmodbus.so otherwise.
find_path(LIBMODBUS_INCLUDE_DIR NAMES modbus/modbus.h)
find_library(LIBMODBUS_LIBRARY NAMES modbus)

if(LIBMODBUS_INCLUDE_DIR AND LIBMODBUS_LIBRARY)
    message(STATUS "BYOB consumer test: using real system libmodbus (${LIBMODBUS_LIBRARY})")
    add_library(external_modbus SHARED IMPORTED)
    set_target_properties(external_modbus PROPERTIES
        IMPORTED_LOCATION "${LIBMODBUS_LIBRARY}"
        INTERFACE_INCLUDE_DIRECTORIES "${LIBMODBUS_INCLUDE_DIR}"
    )
    set(PSB_BYOB_REAL_LIBMODBUS 1)
else()
    message(STATUS "BYOB consumer test: system libmodbus not found, building mock libmodbus.so")
    add_library(external_modbus SHARED mock_modbus.c)
    set_target_properties(external_modbus PROPERTIES OUTPUT_NAME modbus)
    target_include_directories(external_modbus PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
    set(PSB_BYOB_REAL_LIBMODBUS 0)
endif()

# Consumer 1: SHARED .so plugin linking Psb::Sdk + -lmodbus + local "types.h"
add_library(psb_byob_plugin SHARED byob_plugin.cpp)
target_include_directories(psb_byob_plugin PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(psb_byob_plugin PUBLIC Psb::Sdk external_modbus)
target_compile_definitions(psb_byob_plugin PRIVATE PSB_BYOB_REAL_LIBMODBUS=${PSB_BYOB_REAL_LIBMODBUS})
target_compile_features(psb_byob_plugin PUBLIC cxx_std_17)
target_compile_options(psb_byob_plugin PRIVATE -Wall -Wextra)

# Consumer 2: Executable linking psb_byob_plugin + -lmodbus + Psb::Core
# (libpsb_bundled_modbuslib.a) in the SAME binary.
add_executable(psb_coexist_app coexist_app.cpp)
target_link_libraries(psb_coexist_app PRIVATE psb_byob_plugin external_modbus Psb::Core)
target_compile_features(psb_coexist_app PRIVATE cxx_std_17)
target_compile_options(psb_coexist_app PRIVATE -Wall -Wextra)
