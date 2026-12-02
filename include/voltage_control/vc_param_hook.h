/*
 * Copyright (c) 2026 Jianwei
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef VOLTAGE_CONTROL_VC_PARAM_HOOK_H
#define VOLTAGE_CONTROL_VC_PARAM_HOOK_H

#include <zephyr/sys/iterable_sections.h>

#include "voltage_control/vc_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Static iterable hook invoked by vc_runtime on SYS_PARAM_ACTION
 * (SAVE, LOAD, FACTORY_RESET) after core system config completes.
 * Independent modules (e.g. env_monitor) register hooks in ROM via
 * VC_SYS_PARAM_HOOK_DEFINE() with zero coupling inside voltage_control.
 */
struct vc_sys_param_hook {
	int (*on_action)(enum vc_param_action action);
};

#define VC_SYS_PARAM_HOOK_DEFINE(name, fn) \
	const STRUCT_SECTION_ITERABLE(vc_sys_param_hook, name) = { \
		.on_action = (fn), \
	}

#ifdef __cplusplus
}
#endif

#endif /* VOLTAGE_CONTROL_VC_PARAM_HOOK_H */
