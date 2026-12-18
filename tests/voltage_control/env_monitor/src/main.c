/*
 * Copyright (c) 2026 Jianwei
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <errno.h>

#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/kernel.h>
#include <zephyr/settings/settings.h>
#include <zephyr/shell/shell.h>
#include <zephyr/shell/shell_dummy.h>
#include <zephyr/ztest.h>

#include "env_monitor/env_monitor.h"
#include "fake_env_sensor.h"
#include "modbus_adapter/modbus_adapter.h"
#include "reg_store/reg_catalog.h"
#include "reg_store/reg_map.h"
#include "reg_store/reg_schema.h"
#include "voltage_control/vc.h"
#include "voltage_control/vc_types.h"

static const struct device *const ext_dev =
	DEVICE_DT_GET(DT_ALIAS(ext_env_sensor));

static struct vc_ctx *test_vc;
static struct vc_mb_adapter *test_mb;

static void *env_monitor_suite_setup(void)
{
	test_vc = vc_init();
	zassert_not_null(test_vc);
	test_mb = vc_mb_adapter_create();
	zassert_not_null(test_mb);
	return NULL;
}

static void env_monitor_suite_teardown(void *fixture)
{
	ARG_UNUSED(fixture);
	vc_destroy(test_vc);
	test_vc = NULL;
	test_mb = NULL;
}

static uint16_t mb_read_sys_in(uint16_t off)
{
	uint16_t val = 0U;

	zassert_equal(vc_mb_input_rd(test_mb, off, &val), VC_MB_OK);
	return val;
}

static uint16_t mb_read_sys_hold(uint16_t off)
{
	uint16_t val = 0U;

	zassert_equal(vc_mb_holding_rd(test_mb, off, &val), VC_MB_OK);
	return val;
}

/*
 * Tests run in declaration order on native_sim:
 * 1. Verify boot-unplugged state + hot-plug recovery first (while init-fail is active).
 * 2. Verify catalog sort order & Modbus Protocol v3.4 capability flags.
 * 3. Verify transient fetch errors vs persistent FAULT + sentinel reversion + recovery.
 * 4. Verify poll interval pause (0), live reschedule (1..3600), range reject (3601), shell.
 * 5. Verify SYS_PARAM_ACTION SAVE / LOAD / FACTORY_RESET via iterable hook.
 */

ZTEST(env_monitor, test_01_unplugged_at_boot_then_hotplug_recovery)
{
	/* Let initial boot work item attempt device_init() with init-fail active. */
	k_sleep(K_MSEC(50));

	zassert_false(device_is_ready(ext_dev));
	zassert_true(fake_env_sensor_get_init_count(ext_dev) >= 1U);

	/* Absent at boot: PRESENT=0, VALID=0, FAULT=0, sentinels reported, SYS_STATUS=0. */
	zassert_equal(mb_read_sys_in(SYS_EXT_ENV_STATUS), 0U);
	zassert_equal((int16_t)mb_read_sys_in(SYS_EXT_ENV_TEMPERATURE),
		      ENV_TEMP_INVALID_RAW);
	zassert_equal(mb_read_sys_in(SYS_EXT_ENV_HUMIDITY),
		      ENV_HUMIDITY_INVALID_RAW);
	zassert_equal(mb_read_sys_in(SYS_EXT_ENV_PRESSURE),
		      ENV_PRESSURE_INVALID_RAW);
	zassert_equal(mb_read_sys_in(SYS_STATUS), 0U);

	/* Simulate hot-plugging the BME280 with known T/RH/P values. */
	fake_env_sensor_set_values(
		ext_dev,
		(struct sensor_value){ 23, 600000 },   /* 23.6 C -> 236 */
		(struct sensor_value){ 54, 200000 },   /* 54.2 %RH -> 542 */
		(struct sensor_value){ 101, 325000 }); /* 101.325 kPa -> 1013.2 hPa -> 10132 */
	fake_env_sensor_set_init_result(ext_dev, 0);

	/* Wait past reprobe interval (1 s in test config). */
	k_sleep(K_MSEC(1200));

	/* Zephyr 3.7 init_res reset must make device_is_ready() true on recovery. */
	zassert_true(device_is_ready(ext_dev));
	zassert_equal(mb_read_sys_in(SYS_EXT_ENV_STATUS),
		      EXT_ENV_STATUS_PRESENT | EXT_ENV_STATUS_VALID);
	zassert_equal((int16_t)mb_read_sys_in(SYS_EXT_ENV_TEMPERATURE), 236);
	zassert_equal(mb_read_sys_in(SYS_EXT_ENV_HUMIDITY), 542U);
	zassert_equal(mb_read_sys_in(SYS_EXT_ENV_PRESSURE), 10132U);

	/* Verify negative temperature scaling (-4.5 C -> -45). */
	fake_env_sensor_set_values(
		ext_dev,
		(struct sensor_value){ -4, -500000 },
		(struct sensor_value){ 60, 0 },
		(struct sensor_value){ 99, 850000 });
	k_sleep(K_MSEC(1100));

	zassert_equal((int16_t)mb_read_sys_in(SYS_EXT_ENV_TEMPERATURE), -45);
	zassert_equal(mb_read_sys_in(SYS_EXT_ENV_HUMIDITY), 600U);
	zassert_equal(mb_read_sys_in(SYS_EXT_ENV_PRESSURE), 9985U);
}

ZTEST(env_monitor, test_02_catalog_sorted_and_capability_flags)
{
	size_t count = 0U;

	STRUCT_SECTION_COUNT(reg_descriptor, &count);
	zassert_true(count > 0U);

	for (size_t i = 0U; i < count; i++) {
		const struct reg_descriptor *curr = NULL;

		STRUCT_SECTION_GET(reg_descriptor, i, &curr);
		zassert_equal(reg_describe(curr->id), curr,
			      "bsearch failed for reg 0x%08x", curr->id);
		if (i > 0U) {
			const struct reg_descriptor *prev = NULL;

			STRUCT_SECTION_GET(reg_descriptor, i - 1U, &prev);
			zassert_true(prev->id < curr->id,
				     "ROM catalog out of order: 0x%08x >= 0x%08x",
				     prev->id, curr->id);
		}
	}

	zassert_not_null(reg_describe(REG_ENV_MONITOR_ID(
		REG_ENV_MONITOR_FIELD_EXT_ENV_TEMPERATURE)));
	zassert_not_null(reg_describe(REG_ENV_MONITOR_ID(
		REG_ENV_MONITOR_FIELD_EXT_ENV_POLL_INTERVAL)));

	zassert_equal(mb_read_sys_in(SYS_PROTOCOL_MAJOR), VC_PROTOCOL_MAJOR);
	zassert_equal(mb_read_sys_in(SYS_PROTOCOL_MINOR), VC_PROTOCOL_MINOR);
	zassert_not_equal(mb_read_sys_in(SYS_CAPABILITY_FLAGS) & SYS_CAP_EXT_ENV_SENSOR,
			  0U);
}

ZTEST(env_monitor, test_03_transient_and_persistent_fault_and_recovery)
{
	/* Establish known good reading first. */
	fake_env_sensor_set_fetch_result(ext_dev, 0);
	fake_env_sensor_set_values(
		ext_dev,
		(struct sensor_value){ 25, 0 },
		(struct sensor_value){ 50, 0 },
		(struct sensor_value){ 100, 0 });
	zassert_equal(vc_mb_holding_wr(test_mb, SYS_EXT_ENV_POLL_INTERVAL, 1U),
		      VC_MB_OK);
	k_sleep(K_MSEC(50));
	zassert_equal(mb_read_sys_in(SYS_EXT_ENV_STATUS),
		      EXT_ENV_STATUS_PRESENT | EXT_ENV_STATUS_VALID);
	zassert_equal((int16_t)mb_read_sys_in(SYS_EXT_ENV_TEMPERATURE), 250);

	/* Inject fetch error: 1st failure (< threshold 3) must preserve last valid reading. */
	fake_env_sensor_reset_counts(ext_dev);
	fake_env_sensor_set_fetch_result(ext_dev, -EIO);
	k_sleep(K_MSEC(1100));

	uint16_t st1 = mb_read_sys_in(SYS_EXT_ENV_STATUS);

	zassert_true((st1 & EXT_ENV_STATUS_VALID) != 0U);
	zassert_true((st1 & EXT_ENV_STATUS_FAULT) == 0U);
	zassert_equal((int16_t)mb_read_sys_in(SYS_EXT_ENV_TEMPERATURE), 250);

	/* Let 2 more consecutive failures happen (total >= 3 = FAULT_THRESHOLD). */
	k_sleep(K_MSEC(2200));

	uint16_t st_fault = mb_read_sys_in(SYS_EXT_ENV_STATUS);

	zassert_true((st_fault & EXT_ENV_STATUS_PRESENT) != 0U);
	zassert_true((st_fault & EXT_ENV_STATUS_FAULT) != 0U);
	zassert_true((st_fault & EXT_ENV_STATUS_STALE) != 0U);
	zassert_true((st_fault & EXT_ENV_STATUS_VALID) == 0U);
	zassert_equal((int16_t)mb_read_sys_in(SYS_EXT_ENV_TEMPERATURE),
		      ENV_TEMP_INVALID_RAW);
	zassert_equal(mb_read_sys_in(SYS_EXT_ENV_HUMIDITY),
		      ENV_HUMIDITY_INVALID_RAW);
	zassert_equal(mb_read_sys_in(SYS_EXT_ENV_PRESSURE),
		      ENV_PRESSURE_INVALID_RAW);
	/* External sensor fault must NEVER fault the HV system status! */
	zassert_equal(mb_read_sys_in(SYS_STATUS), 0U);

	/* Recover sensor: verify re-init runs and valid readings return. */
	uint32_t inits_before = fake_env_sensor_get_init_count(ext_dev);

	fake_env_sensor_set_values(
		ext_dev,
		(struct sensor_value){ 27, 300000 },
		(struct sensor_value){ 42, 100000 },
		(struct sensor_value){ 101, 500000 });
	fake_env_sensor_set_fetch_result(ext_dev, 0);
	k_sleep(K_MSEC(1200));

	zassert_true(fake_env_sensor_get_init_count(ext_dev) > inits_before);
	zassert_equal(mb_read_sys_in(SYS_EXT_ENV_STATUS),
		      EXT_ENV_STATUS_PRESENT | EXT_ENV_STATUS_VALID);
	zassert_equal((int16_t)mb_read_sys_in(SYS_EXT_ENV_TEMPERATURE), 273);
	zassert_equal(mb_read_sys_in(SYS_EXT_ENV_HUMIDITY), 421U);
	zassert_equal(mb_read_sys_in(SYS_EXT_ENV_PRESSURE), 10150U);
}

ZTEST(env_monitor, test_04_poll_interval_pause_resume_range_and_shell)
{
	const struct shell *sh = shell_backend_dummy_get_ptr();

	/* Out-of-range value rejected via both Modbus and Register Catalog. */
	zassert_equal(vc_mb_holding_wr(test_mb, SYS_EXT_ENV_POLL_INTERVAL, 3601U),
		      VC_MB_ILLEGAL_VALUE);
	union reg_value bad = { .u16 = 3601U };

	zassert_equal(reg_write(REG_ENV_MONITOR_ID(
			REG_ENV_MONITOR_FIELD_EXT_ENV_POLL_INTERVAL),
			bad, K_NO_WAIT), REG_INVALID_VALUE);

	/* Pause polling (interval = 0). */
	zassert_equal(vc_mb_holding_wr(test_mb, SYS_EXT_ENV_POLL_INTERVAL, 0U),
		      VC_MB_OK);
	zassert_equal(mb_read_sys_hold(SYS_EXT_ENV_POLL_INTERVAL), 0U);
	uint16_t st_paused = mb_read_sys_in(SYS_EXT_ENV_STATUS);

	zassert_true((st_paused & EXT_ENV_STATUS_PAUSED) != 0U);
	zassert_true((st_paused & EXT_ENV_STATUS_PRESENT) != 0U);

	/* Confirm zero sensor fetches occur while paused. */
	k_sleep(K_MSEC(50));
	fake_env_sensor_reset_counts(ext_dev);
	k_sleep(K_MSEC(2500));
	zassert_equal(fake_env_sensor_get_fetch_count(ext_dev), 0U);

	/* Resume polling (interval = 1): immediate reschedule must fetch quickly. */
	zassert_equal(vc_mb_holding_wr(test_mb, SYS_EXT_ENV_POLL_INTERVAL, 1U),
		      VC_MB_OK);
	k_sleep(K_MSEC(50));
	zassert_true(fake_env_sensor_get_fetch_count(ext_dev) >= 1U);
	zassert_true((mb_read_sys_in(SYS_EXT_ENV_STATUS) & EXT_ENV_STATUS_PAUSED) == 0U);

	/* Verify shell commands. */
	zassert_equal(shell_execute_cmd(sh, "env status"), 0);
	zassert_equal(shell_execute_cmd(sh, "env interval"), 0);
	zassert_equal(shell_execute_cmd(sh, "env interval 2"), 0);
	zassert_equal(mb_read_sys_hold(SYS_EXT_ENV_POLL_INTERVAL), 2U);
	zassert_equal(shell_execute_cmd(sh, "env interval 3601"), -EINVAL);
	zassert_equal(mb_read_sys_hold(SYS_EXT_ENV_POLL_INTERVAL), 2U);
	zassert_equal(shell_execute_cmd(sh, "env interval 1"), 0);
}

ZTEST(env_monitor, test_05_sys_param_action_nvs_persistence)
{
	/* Write 12 s and save via SYS_PARAM_ACTION. */
	zassert_equal(vc_mb_holding_wr(test_mb, SYS_EXT_ENV_POLL_INTERVAL, 12U),
		      VC_MB_OK);
	zassert_equal(vc_mb_holding_wr(test_mb, SYS_PARAM_ACTION,
				       VC_PARAM_ACTION_SAVE), VC_MB_OK);

	/* Mutate RAM value to 30 s, then LOAD from NVS -> must restore 12 s. */
	zassert_equal(vc_mb_holding_wr(test_mb, SYS_EXT_ENV_POLL_INTERVAL, 30U),
		      VC_MB_OK);
	zassert_equal(mb_read_sys_hold(SYS_EXT_ENV_POLL_INTERVAL), 30U);

	zassert_equal(vc_mb_holding_wr(test_mb, SYS_PARAM_ACTION,
				       VC_PARAM_ACTION_LOAD), VC_MB_OK);
	zassert_equal(mb_read_sys_hold(SYS_EXT_ENV_POLL_INTERVAL), 12U);

	/* FACTORY_RESET -> must restore Kconfig default (1 s) and clear NVS key. */
	zassert_equal(vc_mb_holding_wr(test_mb, SYS_PARAM_ACTION,
				       VC_PARAM_ACTION_FACTORY_RESET), VC_MB_OK);
	zassert_equal(mb_read_sys_hold(SYS_EXT_ENV_POLL_INTERVAL),
		      CONFIG_ENV_MONITOR_DEFAULT_POLL_INTERVAL_S);
}

ZTEST(env_monitor, test_06_bme280_negative_humidity_underflow_clamp)
{
	/*
	 * Simulate upstream Zephyr v3.7.2 bme280_compensate_humidity() unsigned
	 * underflow for negative `h` in dry gas: comp_humidity = 0xFFFFFFF6 ->
	 * val1 = (0xFFFFFFF6 >> 10) = 4194303. Must clamp to 0.0 %RH (0), not
	 * peg to 6553.4 %RH.
	 */
	fake_env_sensor_set_values(
		ext_dev,
		(struct sensor_value){ 22, 0 },
		(struct sensor_value){ 4194303, 990000 },
		(struct sensor_value){ 101, 300000 });
	k_sleep(K_MSEC(1200));
	zassert_equal(mb_read_sys_in(SYS_EXT_ENV_HUMIDITY), 0U);

	/* Values slightly above 100 %RH clamp cleanly to 100.0 %RH (1000). */
	fake_env_sensor_set_values(
		ext_dev,
		(struct sensor_value){ 22, 0 },
		(struct sensor_value){ 100, 500000 },
		(struct sensor_value){ 101, 300000 });
	k_sleep(K_MSEC(1200));
	zassert_equal(mb_read_sys_in(SYS_EXT_ENV_HUMIDITY), 1000U);
}

ZTEST_SUITE(env_monitor, NULL, env_monitor_suite_setup, NULL, NULL,
	    env_monitor_suite_teardown);
