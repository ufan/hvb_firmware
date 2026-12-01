# SPDX-License-Identifier: Apache-2.0

cmake_minimum_required(VERSION 3.20.0)
get_filename_component(HVB_FIRMWARE_ROOT ${CMAKE_CURRENT_SOURCE_DIR}/../../.. ABSOLUTE)
set(ZEPHYR_EXTRA_MODULES ${HVB_FIRMWARE_ROOT})
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(voltage_control_shell)

target_sources(app PRIVATE
	src/main.c
	src/cal_verify.c
	src/mb_shell.c
	src/ss_shell.c
	../common/vc_channel_stub.c
)
target_include_directories(app PRIVATE ${HVB_FIRMWARE_ROOT}/include)
