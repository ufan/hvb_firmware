/*
 * Copyright (c) 2026 Jianwei
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <errno.h>

#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/drivers/gpio/gpio_emul.h>
#include <zephyr/kernel.h>
#include <zephyr/ztest.h>

#include "fake_env_sensor.h"
#include "modbus_adapter/modbus_adapter.h"
#include "reg_store/reg_catalog.h"
#include "reg_store/reg_map.h"
#include "reg_store/reg_schema.h"
#include "voltage_control/vc.h"

static struct vc_ctx *test_vc;
static struct vc_mb_adapter *test_mb;

static void *sys_status_suite_setup(void)
{
	test_vc = vc_init();
	zassert_not_null(test_vc);
	test_mb = vc_mb_adapter_create();
	zassert_not_null(test_mb);
	return NULL;
}

static void sys_status_suite_teardown(void *fixture)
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

ZTEST(sys_status, test_uptime_and_fw_always_available)
{
	union reg_value val = {};

	zassert_equal(reg_read(REG_SYS_STATUS_ID(REG_SYS_STATUS_FIELD_UPTIME), &val),
		      REG_OK);
	zassert_equal(reg_read(REG_SYS_STATUS_ID(REG_SYS_STATUS_FIELD_FW_VERSION), &val),
		      REG_OK);
}

ZTEST(sys_status, test_capability_flag_matches_board_env_kconfig)
{
	uint16_t caps = mb_read_sys_in(SYS_CAPABILITY_FLAGS);

	if (IS_ENABLED(CONFIG_SYS_STATUS_BOARD_ENV)) {
		zassert_not_equal(caps & SYS_CAP_ENV_SENSOR, 0U);
	} else {
		zassert_equal(caps & SYS_CAP_ENV_SENSOR, 0U);
	}
}

#if defined(CONFIG_SYS_STATUS_BOARD_ENV)
ZTEST(sys_status, test_generic_sensor_reads_and_handles_runtime_faults)
{
	const struct device *const dev = DEVICE_DT_GET(DT_ALIAS(board_env_sensor));

	/* Initial read should already be populated from the generic fake sensor. */
	k_sleep(K_MSEC(50));
	zassert_equal((int16_t)mb_read_sys_in(SYS_BOARD_TEMPERATURE), 254);
	zassert_equal(mb_read_sys_in(SYS_BOARD_HUMIDITY), 487U);
	zassert_equal(mb_read_sys_in(SYS_STATUS), 0U);

	/* Update values including negative temperature. */
	fake_env_sensor_set_values(
		dev,
		(struct sensor_value){ -1, -200000 }, /* -1.2 C -> -12 */
		(struct sensor_value){ 65, 300000 },  /* 65.3 %RH -> 653 */
		(struct sensor_value){ 101, 0 });
	k_sleep(K_MSEC(600));
	zassert_equal((int16_t)mb_read_sys_in(SYS_BOARD_TEMPERATURE), -12);
	zassert_equal(mb_read_sys_in(SYS_BOARD_HUMIDITY), 653U);

	/*
	 * Inject runtime -EIO: 1st failed poll (< CONFIG_SYS_STATUS_ENV_FAULT_THRESHOLD=3)
	 * must retain the last valid reading; reaching the 3-strike threshold must publish
	 * invalid sentinels while keeping SYS_STATUS == 0x0000.
	 */
	fake_env_sensor_set_fetch_result(dev, -EIO);
	k_sleep(K_MSEC(600));
	zassert_equal((int16_t)mb_read_sys_in(SYS_BOARD_TEMPERATURE), -12);
	zassert_equal(mb_read_sys_in(SYS_BOARD_HUMIDITY), 653U);
	zassert_equal(mb_read_sys_in(SYS_STATUS), 0U);

	k_sleep(K_MSEC(1200));
	zassert_equal((int16_t)mb_read_sys_in(SYS_BOARD_TEMPERATURE),
		      ENV_TEMP_INVALID_RAW);
	zassert_equal(mb_read_sys_in(SYS_BOARD_HUMIDITY),
		      ENV_HUMIDITY_INVALID_RAW);
	zassert_equal(mb_read_sys_in(SYS_STATUS), 0U);

	/* Recover sensor: live readings must resume. */
	fake_env_sensor_set_values(
		dev,
		(struct sensor_value){ 30, 500000 },
		(struct sensor_value){ 40, 0 },
		(struct sensor_value){ 101, 0 });
	fake_env_sensor_set_fetch_result(dev, 0);
	k_sleep(K_MSEC(600));
	zassert_equal((int16_t)mb_read_sys_in(SYS_BOARD_TEMPERATURE), 305);
	zassert_equal(mb_read_sys_in(SYS_BOARD_HUMIDITY), 400U);
}
#else
ZTEST(sys_status, test_board_env_disabled_reads_zero_and_no_descriptors)
{
	zassert_is_null(reg_describe(REG_SYS_STATUS_ID(
		REG_SYS_STATUS_FIELD_BOARD_TEMPERATURE)));
	zassert_is_null(reg_describe(REG_SYS_STATUS_ID(
		REG_SYS_STATUS_FIELD_BOARD_HUMIDITY)));
	zassert_equal(mb_read_sys_in(SYS_BOARD_TEMPERATURE), 0U);
	zassert_equal(mb_read_sys_in(SYS_BOARD_HUMIDITY), 0U);
}
#endif

#if defined(CONFIG_SYS_STATUS_HEARTBEAT)
ZTEST(sys_status, test_heartbeat_toggles_led0)
{
	const struct gpio_dt_spec led = GPIO_DT_SPEC_GET(DT_ALIAS(led0), gpios);
	int initial = gpio_emul_output_get(led.port, led.pin);
	bool toggled = false;

	for (int i = 0; i < 6; i++) {
		k_sleep(K_MSEC(60));
		if (gpio_emul_output_get(led.port, led.pin) != initial) {
			toggled = true;
			break;
		}
	}
	zassert_true(toggled, "heartbeat LED did not toggle");
}
#endif

ZTEST_SUITE(sys_status, NULL, sys_status_suite_setup, NULL, NULL,
	    sys_status_suite_teardown);
