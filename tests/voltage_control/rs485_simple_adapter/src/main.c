/*
 * Copyright (c) 2026 Jianwei
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <zephyr/ztest.h>

#include "reg_store/reg_catalog.h"
#include "reg_store/reg_schema.h"
#include "rs485_simple_adapter/rs485_simple_adapter.h"
#include "voltage_control/vc.h"
#include "voltage_control/vc_types.h"

static struct vc_ctx *make_ctx(void)
{
	return vc_init();
}

static void destroy_ctx(struct vc_ctx *ctx)
{
	vc_destroy(ctx);
}

static void build_request(uint8_t req[RS485_FRAME_LEN], uint8_t sof, uint8_t reg_sel,
			  int16_t val)
{
	req[0] = sof;
	req[1] = reg_sel;
	req[2] = (uint8_t)((uint16_t)val & 0xFFU);  /* little-endian */
	req[3] = (uint8_t)((uint16_t)val >> 8);
}

static int16_t decode_val(const uint8_t resp[RS485_FRAME_LEN])
{
	return (int16_t)(resp[2] | (resp[3] << 8)); /* little-endian */
}

ZTEST_SUITE(rs485_simple_adapter, NULL, NULL, NULL, NULL, NULL);

/* ---- Unit conversion (pure math, no reg_store/runtime dependency) ---- */

ZTEST(rs485_simple_adapter, test_volts_to_decivolts_exact)
{
	zassert_equal(rs485_volts_to_decivolts(0), 0);
	zassert_equal(rs485_volts_to_decivolts(150), 1500);
	zassert_equal(rs485_volts_to_decivolts(2000), 20000);
	zassert_equal(rs485_volts_to_decivolts(-150), -1500);
}

ZTEST(rs485_simple_adapter, test_decivolts_to_volts_exact_multiples)
{
	zassert_equal(rs485_decivolts_to_volts(0), 0);
	zassert_equal(rs485_decivolts_to_volts(1500), 150);
	zassert_equal(rs485_decivolts_to_volts(20000), 2000);
	zassert_equal(rs485_decivolts_to_volts(-1500), -150);
}

ZTEST(rs485_simple_adapter, test_decivolts_to_volts_rounds_to_nearest)
{
	zassert_equal(rs485_decivolts_to_volts(1503), 150, "150.3V should round down to 150");
	zassert_equal(rs485_decivolts_to_volts(1505), 151, "150.5V should round up to 151");
	zassert_equal(rs485_decivolts_to_volts(1509), 151, "150.9V should round up to 151");
	zassert_equal(rs485_decivolts_to_volts(-1503), -150, "-150.3V should round toward zero");
	zassert_equal(rs485_decivolts_to_volts(-1505), -151, "-150.5V should round away from zero");
}

/* ---- Frame validation (no vc_ctx needed — rejected before any reg access) ---- */

ZTEST(rs485_simple_adapter, test_bad_sof_is_dropped)
{
	uint8_t req[RS485_FRAME_LEN];
	uint8_t resp[RS485_FRAME_LEN];

	build_request(req, 0x00U, 1U, 0);
	zassert_false(rs485_adapter_process_frame(req, resp));
}

ZTEST(rs485_simple_adapter, test_unknown_reg_selector_is_dropped)
{
	uint8_t req[RS485_FRAME_LEN];
	uint8_t resp[RS485_FRAME_LEN];

	build_request(req, 0xAAU, 6U, 0);
	zassert_false(rs485_adapter_process_frame(req, resp));

	build_request(req, 0xAAU, 255U, 0);
	zassert_false(rs485_adapter_process_frame(req, resp));
}

/* ---- Full round trip through reg_store/vc_ctx ---- */

ZTEST(rs485_simple_adapter, test_write_ch0_target_voltage_round_trip)
{
	struct vc_ctx *ctx = make_ctx();
	uint8_t req[RS485_FRAME_LEN];
	uint8_t resp[RS485_FRAME_LEN];
	union reg_value value = {};

	zassert_not_null(ctx);

	build_request(req, 0xAAU, 0U, 1500); /* CH0 target voltage, write 1500 V */
	zassert_true(rs485_adapter_process_frame(req, resp));
	zassert_equal(resp[0], 0x55U);
	zassert_equal(resp[1], 0U);
	zassert_equal(decode_val(resp), 1500);

	zassert_equal(reg_read(REG_VC_ID(0, REG_VC_FIELD_CFG_TARGET_VOLTAGE), &value), REG_OK);
	zassert_equal(value.s16, 15000, "raw register should be in deci-volts");

	destroy_ctx(ctx);
}

ZTEST(rs485_simple_adapter, test_write_ch1_target_voltage_round_trip)
{
	struct vc_ctx *ctx = make_ctx();
	uint8_t req[RS485_FRAME_LEN];
	uint8_t resp[RS485_FRAME_LEN];
	union reg_value value = {};

	zassert_not_null(ctx);

	build_request(req, 0xAAU, 2U, 2000); /* CH1 target voltage, write 2000 V */
	zassert_true(rs485_adapter_process_frame(req, resp));
	zassert_equal(resp[0], 0x55U);
	zassert_equal(resp[1], 2U);
	zassert_equal(decode_val(resp), 2000);

	zassert_equal(reg_read(REG_VC_ID(1, REG_VC_FIELD_CFG_TARGET_VOLTAGE), &value), REG_OK);
	zassert_equal(value.s16, 20000);

	destroy_ctx(ctx);
}

ZTEST(rs485_simple_adapter, test_read_ch0_measured_voltage)
{
	struct vc_ctx *ctx = make_ctx();
	uint8_t req[RS485_FRAME_LEN];
	uint8_t resp[RS485_FRAME_LEN];

	zassert_not_null(ctx);

	/* Request's VAL bytes must be ignored for a read. */
	build_request(req, 0xAAU, 1U, 0x1234);
	zassert_true(rs485_adapter_process_frame(req, resp));
	zassert_equal(resp[0], 0x55U);
	zassert_equal(resp[1], 1U);
	zassert_equal(decode_val(resp), 0, "fresh channel stub reports 0V measured");

	destroy_ctx(ctx);
}

ZTEST(rs485_simple_adapter, test_read_ch1_measured_voltage)
{
	struct vc_ctx *ctx = make_ctx();
	uint8_t req[RS485_FRAME_LEN];
	uint8_t resp[RS485_FRAME_LEN];

	zassert_not_null(ctx);

	build_request(req, 0xAAU, 3U, 0);
	zassert_true(rs485_adapter_process_frame(req, resp));
	zassert_equal(resp[0], 0x55U);
	zassert_equal(resp[1], 3U);
	zassert_equal(decode_val(resp), 0);

	destroy_ctx(ctx);
}

/* ---- Persist command (REG 4/5) ---- */

ZTEST(rs485_simple_adapter, test_persist_ch0_target_voltage)
{
	struct vc_ctx *ctx = make_ctx();
	uint8_t req[RS485_FRAME_LEN];
	uint8_t resp[RS485_FRAME_LEN];
	bool ok;

	zassert_not_null(ctx);

	build_request(req, 0xAAU, 0U, 1500); /* CH0 target voltage, write 1500 V */
	zassert_true(rs485_adapter_process_frame(req, resp));

	build_request(req, 0xAAU, 4U, 0); /* persist CH0 */
	ok = rs485_adapter_process_frame(req, resp);

	/* No settings backend wired into this test build -> storage write
	 * fails and the frame is silently dropped, same as any other
	 * reg_write() failure. With prj_settings.conf, it succeeds and
	 * echoes the persisted value, same shape as a target-voltage write. */
	zassert_equal(ok, IS_ENABLED(CONFIG_SETTINGS));
	if (ok) {
		zassert_equal(resp[0], 0x55U);
		zassert_equal(resp[1], 4U);
		zassert_equal(decode_val(resp), 1500);
	}

	destroy_ctx(ctx);
}

ZTEST(rs485_simple_adapter, test_persist_ch1_target_voltage)
{
	struct vc_ctx *ctx = make_ctx();
	uint8_t req[RS485_FRAME_LEN];
	uint8_t resp[RS485_FRAME_LEN];
	bool ok;

	zassert_not_null(ctx);

	build_request(req, 0xAAU, 2U, 300); /* CH1 target voltage, write 300 V */
	zassert_true(rs485_adapter_process_frame(req, resp));

	build_request(req, 0xAAU, 5U, 0); /* persist CH1 */
	ok = rs485_adapter_process_frame(req, resp);

	zassert_equal(ok, IS_ENABLED(CONFIG_SETTINGS));
	if (ok) {
		zassert_equal(resp[0], 0x55U);
		zassert_equal(resp[1], 5U);
		zassert_equal(decode_val(resp), 300);
	}

	destroy_ctx(ctx);
}

/* ---- Startup config (forced AUTOMATIC mode + current protection disabled) ---- */

ZTEST(rs485_simple_adapter, test_startup_config_forces_automatic_mode_and_disables_protection)
{
	struct vc_ctx *ctx = make_ctx();
	union reg_value value = {};

	zassert_not_null(ctx);
	zassert_equal(rs485_apply_startup_config(), 0);

	zassert_equal(reg_read(REG_VC_GLOBAL_ID(REG_VC_GLOBAL_FIELD_ACTIVE_OPERATING_MODE),
			       &value), REG_OK);
	zassert_equal(value.u16, VC_OPERATING_MODE_AUTOMATIC);

	for (uint8_t ch = 0; ch < 2; ch++) {
		value.u16 = 0xFFFFU;
		zassert_equal(reg_read(REG_VC_ID(ch, REG_VC_FIELD_CURRENT_PROTECTION_MODE),
				       &value), REG_OK);
		zassert_equal(value.u16, VC_PROTECTION_MODE_DISABLED,
			      "channel %d protection should be disabled", ch);
	}

	destroy_ctx(ctx);
}
