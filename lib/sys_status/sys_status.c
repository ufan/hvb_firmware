/*
 * Copyright (c) 2026 Jianwei
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <errno.h>
#include <limits.h>
#include <stdbool.h>
#include <stdint.h>

#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/init.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/atomic.h>

#if defined(CONFIG_SYS_STATUS_HEARTBEAT)
#include <zephyr/drivers/gpio.h>
#endif

#if defined(CONFIG_SYS_STATUS_BOARD_ENV)
#include <zephyr/drivers/sensor.h>
#if defined(CONFIG_I2C)
#include <zephyr/drivers/i2c.h>
#endif
#endif

#include "sys_status/sys_status.h"
#include "reg_store/reg_catalog.h"
#include "reg_store/reg_map.h"
#include "reg_store/reg_schema.h"

LOG_MODULE_REGISTER(sys_status, LOG_LEVEL_INF);

#define SYS_STATUS_LOG_THROTTLE_COUNT 60U

#if defined(CONFIG_SYS_STATUS_HEARTBEAT) && \
	DT_NODE_HAS_STATUS(DT_ALIAS(led0), okay)
#define HAS_HEARTBEAT_LED 1
static const struct gpio_dt_spec sys_run =
	GPIO_DT_SPEC_GET(DT_ALIAS(led0), gpios);
#else
#define HAS_HEARTBEAT_LED 0
#endif

#if defined(CONFIG_SYS_STATUS_BOARD_ENV) && \
	DT_NODE_HAS_STATUS(DT_ALIAS(board_env_sensor), okay)
#define HAS_BOARD_ENV_SENSOR 1
#define BOARD_ENV_NODE DT_ALIAS(board_env_sensor)
static const struct device *const board_env_dev = DEVICE_DT_GET(BOARD_ENV_NODE);
#else
#define HAS_BOARD_ENV_SENSOR 0
#endif

#if defined(CONFIG_SYS_STATUS_BOARD_ENV)
static atomic_t env_temperature = ATOMIC_INIT(ENV_TEMP_INVALID_RAW);
static atomic_t env_humidity = ATOMIC_INIT(ENV_HUMIDITY_INVALID_RAW);

static enum reg_status sys_status_reg_read(const struct reg_descriptor *desc,
					   union reg_value *value)
{
	switch (REG_ID_FIELD(desc->id)) {
	case REG_SYS_STATUS_FIELD_BOARD_TEMPERATURE:
		value->s16 = (int16_t)atomic_get(&env_temperature);
		return REG_OK;
	case REG_SYS_STATUS_FIELD_BOARD_HUMIDITY:
		value->u16 = (uint16_t)atomic_get(&env_humidity);
		return REG_OK;
	default:
		return REG_NOT_FOUND;
	}
}

static const struct reg_owner sys_status_reg_owner = {
	.read = sys_status_reg_read,
};

BUILD_ASSERT(REG_SYS_STATUS_FIELD_BOARD_TEMPERATURE == 0x0001,
	     "BOARD_TEMPERATURE field hex mismatch");
BUILD_ASSERT(REG_SYS_STATUS_FIELD_BOARD_HUMIDITY == 0x0002,
	     "BOARD_HUMIDITY field hex mismatch");

REG_DESCRIPTOR_DEFINE_ID(sys_status_temperature_reg,
	REG_MODULE_SYSTEM_STATUS, 0, 0x0001,
	REG_S16, REG_RO, REG_MEASUREMENT_RAW, NULL, &sys_status_reg_owner);
REG_DESCRIPTOR_DEFINE_ID(sys_status_humidity_reg,
	REG_MODULE_SYSTEM_STATUS, 0, 0x0002,
	REG_U16, REG_RO, REG_MEASUREMENT_RAW, NULL, &sys_status_reg_owner);
#endif /* CONFIG_SYS_STATUS_BOARD_ENV */

#if HAS_BOARD_ENV_SENSOR && \
	DT_NODE_HAS_COMPAT(BOARD_ENV_NODE, sensirion_sht3xd) && \
	defined(CONFIG_I2C)
/* SHT3x warm-reset workaround: force sensor out of periodic mode before driver init. */
#define SHT3XD_CMD_BREAK 0x3093

static int sht3x_pre_init(void)
{
	const struct device *i2c = DEVICE_DT_GET(DT_BUS(BOARD_ENV_NODE));
	uint8_t cmd[2] = { SHT3XD_CMD_BREAK >> 8, SHT3XD_CMD_BREAK & 0xFF };
	int ret;

	if (!device_is_ready(i2c)) {
		return 0;
	}

	ret = i2c_write(i2c, cmd, sizeof(cmd), DT_REG_ADDR(BOARD_ENV_NODE));
	if (ret < 0) {
		LOG_WRN("SHT3x BREAK failed: %d", ret);
	}
	k_busy_wait(2000);
	return 0;
}

SYS_INIT(sht3x_pre_init, POST_KERNEL, 80);
#endif

#if HAS_BOARD_ENV_SENSOR
static uint32_t board_env_fail_count;
static bool board_env_has_valid;

static void board_env_try_bus_recover(void)
{
#if defined(CONFIG_I2C) && DT_ON_BUS(BOARD_ENV_NODE, i2c)
	const struct device *bus = DEVICE_DT_GET(DT_BUS(BOARD_ENV_NODE));

	if (device_is_ready(bus)) {
		int rc = i2c_recover_bus(bus);

		if (rc < 0 && rc != -ENOSYS) {
			LOG_DBG("board-env I2C bus recovery returned %d", rc);
		}
	}
#endif
}

static int16_t clamp_temp_01c(const struct sensor_value *val)
{
	int32_t raw = val->val1 * 10 + val->val2 / 100000;

	if (raw <= ENV_TEMP_INVALID_RAW) {
		return (int16_t)(ENV_TEMP_INVALID_RAW + 1);
	}
	if (raw > INT16_MAX) {
		return INT16_MAX;
	}
	return (int16_t)raw;
}

static uint16_t clamp_humid_01pct(const struct sensor_value *val)
{
	int32_t raw = val->val1 * 10 + val->val2 / 100000;

	if (raw < 0) {
		return 0U;
	}
	if (raw >= (int32_t)ENV_HUMIDITY_INVALID_RAW) {
		return (uint16_t)(ENV_HUMIDITY_INVALID_RAW - 1U);
	}
	return (uint16_t)raw;
}

static void read_environment(void)
{
	struct sensor_value temp = { 0 };
	struct sensor_value hum = { 0 };
	int ret;

	if (!device_is_ready(board_env_dev)) {
		atomic_set(&env_temperature, ENV_TEMP_INVALID_RAW);
		atomic_set(&env_humidity, ENV_HUMIDITY_INVALID_RAW);
		return;
	}

	ret = sensor_sample_fetch(board_env_dev);
	if (ret < 0) {
		board_env_try_bus_recover();
		k_sleep(K_MSEC(50));
		ret = sensor_sample_fetch(board_env_dev);
	}
	if (ret < 0) {
		board_env_fail_count++;
		if (board_env_fail_count == 1U ||
		    ((board_env_fail_count - 1U) % SYS_STATUS_LOG_THROTTLE_COUNT) == 0U) {
			LOG_WRN("board env sensor fetch failed (%d, failures=%u)",
				ret, board_env_fail_count);
		}
		if (!board_env_has_valid ||
		    board_env_fail_count >= CONFIG_SYS_STATUS_ENV_FAULT_THRESHOLD) {
			atomic_set(&env_temperature, ENV_TEMP_INVALID_RAW);
			atomic_set(&env_humidity, ENV_HUMIDITY_INVALID_RAW);
			board_env_has_valid = false;
		}
		return;
	}

	int rc_t = sensor_channel_get(board_env_dev, SENSOR_CHAN_AMBIENT_TEMP, &temp);
	int rc_h = sensor_channel_get(board_env_dev, SENSOR_CHAN_HUMIDITY, &hum);

	if (rc_t < 0 && rc_h < 0) {
		board_env_fail_count++;
		if (board_env_fail_count == 1U ||
		    ((board_env_fail_count - 1U) % SYS_STATUS_LOG_THROTTLE_COUNT) == 0U) {
			LOG_WRN("board env channel_get failed (t=%d, h=%d)", rc_t, rc_h);
		}
		if (!board_env_has_valid ||
		    board_env_fail_count >= CONFIG_SYS_STATUS_ENV_FAULT_THRESHOLD) {
			atomic_set(&env_temperature, ENV_TEMP_INVALID_RAW);
			atomic_set(&env_humidity, ENV_HUMIDITY_INVALID_RAW);
			board_env_has_valid = false;
		}
		return;
	}

	if (board_env_fail_count > 0U) {
		LOG_INF("board env sensor recovered after %u failures",
			board_env_fail_count);
		board_env_fail_count = 0U;
	}
	board_env_has_valid = true;

	atomic_set(&env_temperature,
		   (atomic_val_t)(rc_t == 0 ? clamp_temp_01c(&temp)
					    : ENV_TEMP_INVALID_RAW));
	atomic_set(&env_humidity,
		   (atomic_val_t)(rc_h == 0 ? clamp_humid_01pct(&hum)
					    : ENV_HUMIDITY_INVALID_RAW));
}
#endif /* HAS_BOARD_ENV_SENSOR */

#if HAS_HEARTBEAT_LED || HAS_BOARD_ENV_SENSOR
static K_KERNEL_STACK_DEFINE(sys_status_stack,
			     CONFIG_SYS_STATUS_THREAD_STACK_SIZE);
static struct k_thread sys_status_thread;
static struct k_sem wake_sem;
static struct k_timer sys_status_timer;

static bool heartbeat_active;
static bool board_env_active;
static uint32_t worker_tick_ms;
static uint32_t sensor_tick_divisor = 1U;

static void sys_status_timer_handler(struct k_timer *timer)
{
	ARG_UNUSED(timer);
	k_sem_give(&wake_sem);
}

static void sys_status_worker(void *p1, void *p2, void *p3)
{
	ARG_UNUSED(p1);
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);

	uint32_t tick_count = 0U;

#if HAS_BOARD_ENV_SENSOR
	if (board_env_active) {
		read_environment();
	}
#endif

	while (true) {
		k_sem_take(&wake_sem, K_FOREVER);
		tick_count++;

#if HAS_HEARTBEAT_LED
		if (heartbeat_active) {
			(void)gpio_pin_toggle_dt(&sys_run);
		}
#endif

#if HAS_BOARD_ENV_SENSOR
		if (board_env_active && (tick_count % sensor_tick_divisor == 0U)) {
			read_environment();
		}
#endif
	}
}
#endif /* HAS_HEARTBEAT_LED || HAS_BOARD_ENV_SENSOR */

static int sys_status_init(void)
{
#if HAS_HEARTBEAT_LED
	if (!gpio_is_ready_dt(&sys_run)) {
		LOG_WRN("heartbeat LED GPIO not ready; continuing without LED");
	} else {
		int rc = gpio_pin_configure_dt(&sys_run, GPIO_OUTPUT_INACTIVE);

		if (rc < 0) {
			LOG_WRN("heartbeat LED configure failed (%d); continuing without LED",
				rc);
		} else {
			heartbeat_active = true;
		}
	}
#elif defined(CONFIG_SYS_STATUS_HEARTBEAT)
	LOG_WRN("CONFIG_SYS_STATUS_HEARTBEAT enabled without led0 DT alias");
#endif

#if HAS_BOARD_ENV_SENSOR
	if (!device_is_ready(board_env_dev)) {
		LOG_WRN("board env sensor not ready; environment data unavailable");
	} else {
		board_env_active = true;
	}
#elif defined(CONFIG_SYS_STATUS_BOARD_ENV)
	LOG_WRN("CONFIG_SYS_STATUS_BOARD_ENV enabled without board-env-sensor DT alias");
#endif

#if HAS_HEARTBEAT_LED || HAS_BOARD_ENV_SENSOR
	if (!heartbeat_active && !board_env_active) {
		LOG_INF("initialized (no active peripherals; worker not started)");
		return 0;
	}

#if HAS_HEARTBEAT_LED && HAS_BOARD_ENV_SENSOR
	if (heartbeat_active) {
		worker_tick_ms = CONFIG_SYS_STATUS_HEARTBEAT_INTERVAL_MS;
		sensor_tick_divisor = CONFIG_SYS_STATUS_SENSOR_INTERVAL_MS /
				      CONFIG_SYS_STATUS_HEARTBEAT_INTERVAL_MS;
		if (sensor_tick_divisor == 0U) {
			sensor_tick_divisor = 1U;
		}
	} else {
		worker_tick_ms = CONFIG_SYS_STATUS_SENSOR_INTERVAL_MS;
		sensor_tick_divisor = 1U;
	}
#elif HAS_HEARTBEAT_LED
	worker_tick_ms = CONFIG_SYS_STATUS_HEARTBEAT_INTERVAL_MS;
	sensor_tick_divisor = 1U;
#else
	worker_tick_ms = CONFIG_SYS_STATUS_SENSOR_INTERVAL_MS;
	sensor_tick_divisor = 1U;
#endif

	k_sem_init(&wake_sem, 0, 1);
	k_timer_init(&sys_status_timer, sys_status_timer_handler, NULL);
	k_timer_start(&sys_status_timer, K_MSEC(worker_tick_ms),
		      K_MSEC(worker_tick_ms));

	k_thread_create(&sys_status_thread, sys_status_stack,
			K_KERNEL_STACK_SIZEOF(sys_status_stack),
			sys_status_worker, NULL, NULL, NULL,
			CONFIG_SYS_STATUS_THREAD_PRIORITY, 0, K_NO_WAIT);
	k_thread_name_set(&sys_status_thread, "sys_status");

	LOG_INF("initialized (heartbeat=%s board_env=%s tick=%ums)",
		heartbeat_active ? "on" : "off",
		board_env_active ? "on" : "off",
		worker_tick_ms);
#else
	LOG_INF("initialized (no peripherals configured)");
#endif

	return 0;
}

SYS_INIT(sys_status_init, POST_KERNEL, 95);
