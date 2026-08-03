/*
 * Copyright (c) 2026 Jianwei
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef RS485_SIMPLE_ADAPTER_RS485_SIMPLE_ADAPTER_H
#define RS485_SIMPLE_ADAPTER_RS485_SIMPLE_ADAPTER_H

#include <stdbool.h>
#include <stdint.h>

#define RS485_FRAME_LEN 4U

/*
 * Raw register unit is 0.1 V/LSB (see lib/voltage_control/Kconfig:
 * VC_MAX_TARGET_VOLTAGE, VC_CURRENT_UNIT_EXP help text). Convert to/from
 * whole volts at the wire boundary. Exposed (not static) so the rounding
 * behavior is directly unit-testable without any reg_store/runtime setup.
 */
int16_t rs485_decivolts_to_volts(int16_t raw_decivolts);
int16_t rs485_volts_to_decivolts(int16_t volts);

/*
 * Forces AUTOMATIC operating mode and disables current protection on both
 * channels via reg_write(). Pure register-catalog logic, no UART/GPIO
 * involved — safe to call and unit-test without real hardware. Returns 0
 * on success, negative errno otherwise.
 */
int rs485_apply_startup_config(void);

/*
 * Pure frame dispatch logic — no UART/GPIO involved, hardware-independent,
 * unit-testable on native_posix. Returns true if resp[] was populated and
 * should be transmitted; false means "drop silently" (bad SOF, unknown REG
 * selector, or a reg_store I/O error).
 */
bool rs485_adapter_process_frame(const uint8_t req[RS485_FRAME_LEN],
				 uint8_t resp[RS485_FRAME_LEN]);

/*
 * Calls rs485_apply_startup_config() then starts the UART/DE-GPIO link.
 * Call once after vc_ctx_start(). Returns 0 on success, negative errno
 * otherwise. Only defined when CONFIG_UI_RS485_SIMPLE is enabled.
 */
int rs485_simple_adapter_init(void);

#endif /* RS485_SIMPLE_ADAPTER_RS485_SIMPLE_ADAPTER_H */
