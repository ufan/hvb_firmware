/*
 * Copyright (c) 2026 Jianwei
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <zephyr/kernel.h>
#include <zephyr/sys/printk.h>

#include "voltage_control/vc.h"

#if IS_ENABLED(CONFIG_UI_MODBUS_RTU)
#include "modbus_adapter/modbus_adapter.h"
#endif

#if IS_ENABLED(CONFIG_UI_RS485_SIMPLE)
#include "rs485_simple_adapter/rs485_simple_adapter.h"
#endif

#if IS_ENABLED(CONFIG_VC_SHELL)
#include "voltage_control/vc_shell.h"
#endif

int main(void)
{
	struct vc_ctx *ctx = vc_init();

	if (!ctx) {
		printk("Failed to init vc\n");
		return 0;
	}

	int ret = vc_ctx_start(ctx);

	if (ret != VC_OK) {
		printk("Failed to start vc: %d\n", ret);
		return 0;
	}

#if IS_ENABLED(CONFIG_UI_MODBUS_RTU)
	ret = modbus_adapter_init();
	if (ret < 0) {
		return 0;
	}
#endif

#if IS_ENABLED(CONFIG_UI_RS485_SIMPLE)
	ret = rs485_simple_adapter_init();
	if (ret < 0) {
		printk("Failed to init RS485 simple adapter: %d\n", ret);
		return 0;
	}
#endif

#if IS_ENABLED(CONFIG_VC_SHELL)
	vc_shell_init();
#endif

	printk("psb_controller ready\n");
	return 0;
}
