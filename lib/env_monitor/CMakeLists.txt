# SPDX-License-Identifier: Apache-2.0

if(CONFIG_ENV_MONITOR)
zephyr_library_named(env_monitor)
zephyr_library_sources(env_monitor.c)
zephyr_library_sources_ifdef(CONFIG_ENV_MONITOR_SHELL env_monitor_shell.c)
zephyr_include_directories(${CMAKE_CURRENT_SOURCE_DIR}/../../include)
endif()
