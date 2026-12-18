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
#include <zephyr/drivers/sensor.h>
#include <zephyr/init.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#if defined(CONFIG_I2C)
#include <zephyr/drivers/i2c.h>
#endif

#if defined(CONFIG_ENV_MONITOR_SETTINGS)
#include <zephyr/settings/settings.h>
#include "voltage_control/vc_param_hook.h"
#endif

#include "env_monitor/env_monitor.h"
#include "reg_store/reg_catalog.h"
#include "reg_store/reg_map.h"
#include "reg_store/reg_schema.h"

LOG_MODULE_REGISTER(env_monitor, LOG_LEVEL_INF);

#if DT_NODE_HAS_STATUS(DT_ALIAS(ext_env_sensor), okay)
#define HAS_EXT_ENV_SENSOR 1
#define EXT_ENV_NODE DT_ALIAS(ext_env_sensor)
static const struct device *const ext_env_dev = DEVICE_DT_GET(EXT_ENV_NODE);
#else
#define HAS_EXT_ENV_SENSOR 0
static const struct device *const ext_env_dev;
#endif

#define ENV_MON_SETTINGS_KEY "env_mon/poll_s"

static K_MUTEX_DEFINE(env_lock);
static K_THREAD_STACK_DEFINE(env_mon_wq_stack,
			     CONFIG_ENV_MONITOR_THREAD_STACK_SIZE);
static struct k_work_q env_mon_wq;
static struct k_work_delayable env_mon_work;

static int16_t env_temp_raw = ENV_TEMP_INVALID_RAW;
static uint16_t env_hum_raw = ENV_HUMIDITY_INVALID_RAW;
static uint16_t env_press_raw = ENV_PRESSURE_INVALID_RAW;
static uint16_t env_status_bits;
static uint16_t env_poll_interval_s = CONFIG_ENV_MONITOR_DEFAULT_POLL_INTERVAL_S;
static uint32_t env_consecutive_errors;
static int64_t env_last_valid_ms;
static bool env_has_valid;
static bool env_present;
static bool env_deferred_init_supported = true;
static bool env_error_logged;
static bool env_wq_started;

static int16_t convert_temp_01c(const struct sensor_value *val)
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

static uint16_t convert_hum_01pct(const struct sensor_value *val)
{
	/*
	 * Guard against upstream Zephyr v3.7.2 bme280_compensate_humidity():
	 * negative `h` is not clamped to 0 before `(uint32_t)(h >> 12)`, so in
	 * dry gas (~0 %RH) bit 31 propagates into bit 21 of `val->val1`
	 * (>= 2,097,152, i.e. ~4.19M %RH). Treat wrapped values as 0.0 %RH.
	 */
	if (val->val1 < 0 || val->val1 >= (1 << 20)) {
		return 0U;
	}

	int32_t raw = val->val1 * 10 + val->val2 / 100000;

	if (raw < 0) {
		return 0U;
	}
	if (raw > 1000) {
		return 1000U;
	}
	return (uint16_t)raw;
}

static uint16_t convert_press_01hpa(const struct sensor_value *val)
{
	/* Zephyr SENSOR_CHAN_PRESS reports kPa (1 kPa = 10 hPa = 100 * 0.1 hPa). */
	int32_t raw = val->val1 * 100 + val->val2 / 10000;

	if (raw < 0) {
		return 0U;
	}
	if (raw >= (int32_t)ENV_PRESSURE_INVALID_RAW) {
		return (uint16_t)(ENV_PRESSURE_INVALID_RAW - 1U);
	}
	return (uint16_t)raw;
}

static void env_try_bus_recover(void)
{
#if HAS_EXT_ENV_SENSOR && defined(CONFIG_I2C) && DT_ON_BUS(EXT_ENV_NODE, i2c)
	const struct device *bus = DEVICE_DT_GET(DT_BUS(EXT_ENV_NODE));

	if (device_is_ready(bus)) {
		int rc = i2c_recover_bus(bus);

		if (rc < 0 && rc != -ENOSYS) {
			LOG_DBG("ext-env I2C bus recovery returned %d", rc);
		}
	}
#endif
}

static bool env_try_device_init(const struct device *dev)
{
	int rc;

	if (dev == NULL) {
		return false;
	}
	if (!env_deferred_init_supported) {
		return device_is_ready(dev);
	}

	rc = device_init(dev);
	if (rc == 0) {
		/*
		 * Zephyr 3.7 do_device_init() does not reset init_res back to 0
		 * when a previously failed deferred device succeeds on retry.
		 */
		dev->state->init_res = 0U;
		return device_is_ready(dev);
	}
	if (rc == -ENOENT) {
		/* Device is not marked zephyr,deferred-init. */
		env_deferred_init_supported = false;
		return device_is_ready(dev);
	}

	return false;
}

static uint16_t compute_status_locked(void)
{
	uint16_t st = env_status_bits;

	if (env_has_valid && env_poll_interval_s > 0U &&
	    (st & EXT_ENV_STATUS_PAUSED) == 0U) {
		int64_t age_ms = k_uptime_get() - env_last_valid_ms;
		int64_t stale_limit_ms = (int64_t)env_poll_interval_s * 3000LL;

		if (age_ms > stale_limit_ms) {
			st |= EXT_ENV_STATUS_STALE;
		}
	}

	return st;
}

static void env_mon_work_handler(struct k_work *work)
{
	ARG_UNUSED(work);

	uint16_t interval_s;
	bool in_fault;
	bool need_init;

	k_mutex_lock(&env_lock, K_FOREVER);
	interval_s = env_poll_interval_s;
	if (interval_s == 0U) {
		env_status_bits |= EXT_ENV_STATUS_PAUSED;
		k_mutex_unlock(&env_lock);
		return;
	}
	env_status_bits &= (uint16_t)~EXT_ENV_STATUS_PAUSED;
	in_fault = (env_status_bits & EXT_ENV_STATUS_FAULT) != 0U;
	need_init = (ext_env_dev != NULL) &&
		    (!device_is_ready(ext_env_dev) || in_fault);
	k_mutex_unlock(&env_lock);

	if (ext_env_dev == NULL) {
		return;
	}

	if (need_init) {
		if (in_fault) {
			env_try_bus_recover();
		}
		if (!env_try_device_init(ext_env_dev)) {
			env_try_bus_recover();

			k_mutex_lock(&env_lock, K_FOREVER);
			if (!env_error_logged) {
				LOG_WRN("ext-env sensor not ready; retrying every %us",
					CONFIG_ENV_MONITOR_REPROBE_INTERVAL_S);
				env_error_logged = true;
			}
			if (env_present) {
				env_status_bits |= EXT_ENV_STATUS_FAULT | EXT_ENV_STATUS_STALE;
				env_status_bits &= (uint16_t)~EXT_ENV_STATUS_VALID;
				env_temp_raw = ENV_TEMP_INVALID_RAW;
				env_hum_raw = ENV_HUMIDITY_INVALID_RAW;
				env_press_raw = ENV_PRESSURE_INVALID_RAW;
				env_has_valid = false;
			} else {
				env_status_bits &= (uint16_t)~(EXT_ENV_STATUS_PRESENT |
							       EXT_ENV_STATUS_VALID |
							       EXT_ENV_STATUS_STALE |
							       EXT_ENV_STATUS_FAULT);
			}
			uint16_t cur_interval = env_poll_interval_s;
			k_mutex_unlock(&env_lock);

			if (cur_interval > 0U) {
				k_work_reschedule_for_queue(
					&env_mon_wq, &env_mon_work,
					K_SECONDS(CONFIG_ENV_MONITOR_REPROBE_INTERVAL_S));
			}
			return;
		}

		k_mutex_lock(&env_lock, K_FOREVER);
		if (!env_present || env_error_logged) {
			LOG_INF("ext-env sensor initialized");
		}
		env_present = true;
		env_status_bits |= EXT_ENV_STATUS_PRESENT;
		k_mutex_unlock(&env_lock);
	} else {
		k_mutex_lock(&env_lock, K_FOREVER);
		if (!env_present) {
			env_present = true;
			env_status_bits |= EXT_ENV_STATUS_PRESENT;
		}
		k_mutex_unlock(&env_lock);
	}

	struct sensor_value temp = { 0 };
	struct sensor_value hum = { 0 };
	struct sensor_value press = { 0 };
	int rc_t = -EIO;
	int rc_h = -EIO;
	int rc_p = -EIO;
	int ret = sensor_sample_fetch(ext_env_dev);

	if (ret == 0) {
		rc_t = sensor_channel_get(ext_env_dev, SENSOR_CHAN_AMBIENT_TEMP, &temp);
		rc_h = sensor_channel_get(ext_env_dev, SENSOR_CHAN_HUMIDITY, &hum);
		rc_p = sensor_channel_get(ext_env_dev, SENSOR_CHAN_PRESS, &press);
		if (rc_t < 0 && rc_h < 0 && rc_p < 0) {
			ret = rc_t;
		}
	}

	if (ret < 0) {
		env_try_bus_recover();

		k_mutex_lock(&env_lock, K_FOREVER);
		env_consecutive_errors++;
		if (!env_error_logged) {
			LOG_WRN("ext-env sample fetch failed (%d, consecutive=%u)",
				ret, env_consecutive_errors);
			env_error_logged = true;
		}

		uint32_t next_delay_s = env_poll_interval_s;

		if (env_consecutive_errors >= CONFIG_ENV_MONITOR_FAULT_THRESHOLD) {
			env_status_bits |= EXT_ENV_STATUS_FAULT | EXT_ENV_STATUS_STALE;
			env_status_bits &= (uint16_t)~EXT_ENV_STATUS_VALID;
			env_temp_raw = ENV_TEMP_INVALID_RAW;
			env_hum_raw = ENV_HUMIDITY_INVALID_RAW;
			env_press_raw = ENV_PRESSURE_INVALID_RAW;
			env_has_valid = false;
			next_delay_s = CONFIG_ENV_MONITOR_REPROBE_INTERVAL_S;
		} else if (env_has_valid) {
			int64_t age_ms = k_uptime_get() - env_last_valid_ms;
			int64_t stale_limit_ms = (int64_t)env_poll_interval_s * 3000LL;

			if (age_ms > stale_limit_ms) {
				env_status_bits |= EXT_ENV_STATUS_STALE;
			}
		}

		uint16_t cur_interval = env_poll_interval_s;
		k_mutex_unlock(&env_lock);

		if (cur_interval > 0U) {
			k_work_reschedule_for_queue(&env_mon_wq, &env_mon_work,
						    K_SECONDS(next_delay_s));
		}
		return;
	}

	int16_t t_raw = (rc_t == 0) ? convert_temp_01c(&temp) : ENV_TEMP_INVALID_RAW;
	uint16_t h_raw = (rc_h == 0) ? convert_hum_01pct(&hum) : ENV_HUMIDITY_INVALID_RAW;
	uint16_t p_raw = (rc_p == 0) ? convert_press_01hpa(&press) : ENV_PRESSURE_INVALID_RAW;

	k_mutex_lock(&env_lock, K_FOREVER);
	if (env_error_logged) {
		LOG_INF("ext-env sensor online");
		env_error_logged = false;
	}
	env_temp_raw = t_raw;
	env_hum_raw = h_raw;
	env_press_raw = p_raw;
	env_consecutive_errors = 0U;
	env_last_valid_ms = k_uptime_get();
	env_has_valid = true;
	env_present = true;
	env_status_bits |= EXT_ENV_STATUS_PRESENT | EXT_ENV_STATUS_VALID;
	env_status_bits &= (uint16_t)~(EXT_ENV_STATUS_STALE | EXT_ENV_STATUS_FAULT);

	uint16_t cur_interval = env_poll_interval_s;
	k_mutex_unlock(&env_lock);

	if (cur_interval > 0U) {
		k_work_reschedule_for_queue(&env_mon_wq, &env_mon_work,
					    K_SECONDS(cur_interval));
	}
}

int env_monitor_get_poll_interval(uint16_t *interval_s)
{
	if (interval_s == NULL) {
		return -EINVAL;
	}

	k_mutex_lock(&env_lock, K_FOREVER);
	*interval_s = env_poll_interval_s;
	k_mutex_unlock(&env_lock);
	return 0;
}

int env_monitor_set_poll_interval(uint16_t interval_s)
{
	if (interval_s > ENV_MONITOR_MAX_POLL_INTERVAL_S) {
		return -EINVAL;
	}

	k_mutex_lock(&env_lock, K_FOREVER);
	env_poll_interval_s = interval_s;
	if (interval_s == 0U) {
		env_status_bits |= EXT_ENV_STATUS_PAUSED;
	} else {
		env_status_bits &= (uint16_t)~EXT_ENV_STATUS_PAUSED;
	}
	bool started = env_wq_started;
	k_mutex_unlock(&env_lock);

	if (started) {
		if (interval_s == 0U) {
			(void)k_work_cancel_delayable(&env_mon_work);
		} else {
			(void)k_work_reschedule_for_queue(&env_mon_wq, &env_mon_work,
							  K_NO_WAIT);
		}
	}

	return 0;
}

/* ------------------------------------------------------------------ */
/* Register Catalog descriptors (REG_MODULE_ENV_MONITOR = 4)           */
/* ------------------------------------------------------------------ */

static enum reg_status env_monitor_reg_read(const struct reg_descriptor *desc,
					    union reg_value *value)
{
	if (value == NULL) {
		return REG_INVALID_ARGUMENT;
	}

	k_mutex_lock(&env_lock, K_FOREVER);
	switch (REG_ID_FIELD(desc->id)) {
	case REG_ENV_MONITOR_FIELD_EXT_ENV_TEMPERATURE:
		value->s16 = env_temp_raw;
		break;
	case REG_ENV_MONITOR_FIELD_EXT_ENV_HUMIDITY:
		value->u16 = env_hum_raw;
		break;
	case REG_ENV_MONITOR_FIELD_EXT_ENV_PRESSURE:
		value->u16 = env_press_raw;
		break;
	case REG_ENV_MONITOR_FIELD_EXT_ENV_STATUS:
		value->u16 = compute_status_locked();
		break;
	case REG_ENV_MONITOR_FIELD_EXT_ENV_POLL_INTERVAL:
		value->u16 = env_poll_interval_s;
		break;
	default:
		k_mutex_unlock(&env_lock);
		return REG_NOT_FOUND;
	}
	k_mutex_unlock(&env_lock);
	return REG_OK;
}

static enum reg_status env_monitor_reg_write(const struct reg_descriptor *desc,
					     union reg_value value,
					     k_timeout_t timeout)
{
	ARG_UNUSED(timeout);

	if (REG_ID_FIELD(desc->id) != REG_ENV_MONITOR_FIELD_EXT_ENV_POLL_INTERVAL) {
		return REG_READ_ONLY;
	}

	return env_monitor_set_poll_interval(value.u16) == 0 ? REG_OK : REG_INVALID_VALUE;
}

static const struct reg_owner env_monitor_reg_owner = {
	.read = env_monitor_reg_read,
	.write = env_monitor_reg_write,
};

BUILD_ASSERT(REG_ENV_MONITOR_FIELD_EXT_ENV_TEMPERATURE == 0x0001,
	     "EXT_ENV_TEMPERATURE field hex mismatch");
BUILD_ASSERT(REG_ENV_MONITOR_FIELD_EXT_ENV_HUMIDITY == 0x0002,
	     "EXT_ENV_HUMIDITY field hex mismatch");
BUILD_ASSERT(REG_ENV_MONITOR_FIELD_EXT_ENV_PRESSURE == 0x0003,
	     "EXT_ENV_PRESSURE field hex mismatch");
BUILD_ASSERT(REG_ENV_MONITOR_FIELD_EXT_ENV_STATUS == 0x0004,
	     "EXT_ENV_STATUS field hex mismatch");
BUILD_ASSERT(REG_ENV_MONITOR_FIELD_EXT_ENV_POLL_INTERVAL == 0x0101,
	     "EXT_ENV_POLL_INTERVAL field hex mismatch");

REG_DESCRIPTOR_DEFINE_ID(env_monitor_temperature_reg,
	REG_MODULE_ENV_MONITOR, 0, 0x0001,
	REG_S16, REG_RO, REG_MEASUREMENT_RAW, NULL, &env_monitor_reg_owner);
REG_DESCRIPTOR_DEFINE_ID(env_monitor_humidity_reg,
	REG_MODULE_ENV_MONITOR, 0, 0x0002,
	REG_U16, REG_RO, REG_MEASUREMENT_RAW, NULL, &env_monitor_reg_owner);
REG_DESCRIPTOR_DEFINE_ID(env_monitor_pressure_reg,
	REG_MODULE_ENV_MONITOR, 0, 0x0003,
	REG_U16, REG_RO, REG_MEASUREMENT_RAW, NULL, &env_monitor_reg_owner);
REG_DESCRIPTOR_DEFINE_ID(env_monitor_status_reg,
	REG_MODULE_ENV_MONITOR, 0, 0x0004,
	REG_U16, REG_RO, REG_RUNTIME_STATE, NULL, &env_monitor_reg_owner);
REG_DESCRIPTOR_DEFINE_ID(env_monitor_poll_interval_reg,
	REG_MODULE_ENV_MONITOR, 0, 0x0101,
	REG_U16, REG_RW, REG_CONFIG, NULL, &env_monitor_reg_owner);

/* ------------------------------------------------------------------ */
/* Settings persistence + decoupled SYS_PARAM_ACTION iterable hook     */
/* ------------------------------------------------------------------ */

#if defined(CONFIG_ENV_MONITOR_SETTINGS)
struct env_settings_ctx {
	uint16_t poll_s;
	bool found;
};

static int env_settings_loader(const char *name, size_t len,
			       settings_read_cb read_cb, void *cb_arg,
			       void *param)
{
	struct env_settings_ctx *ctx = param;

	ARG_UNUSED(name);

	if (len != sizeof(ctx->poll_s)) {
		return -EINVAL;
	}
	if (read_cb(cb_arg, &ctx->poll_s, sizeof(ctx->poll_s)) < 0) {
		return -EIO;
	}
	ctx->found = true;
	return 0;
}

static int env_settings_load_interval(uint16_t *out_s)
{
	struct env_settings_ctx ctx = { .poll_s = 0U, .found = false };
	int rc = settings_load_subtree_direct(ENV_MON_SETTINGS_KEY,
					      env_settings_loader, &ctx);

	if (rc < 0) {
		return rc;
	}
	if (!ctx.found) {
		return -ENOENT;
	}
	if (ctx.poll_s > ENV_MONITOR_MAX_POLL_INTERVAL_S) {
		return -EINVAL;
	}
	*out_s = ctx.poll_s;
	return 0;
}

static int env_monitor_on_param_action(enum vc_param_action action)
{
	uint16_t val;
	int rc;

	switch (action) {
	case VC_PARAM_ACTION_NONE:
		return 0;
	case VC_PARAM_ACTION_SAVE:
		(void)env_monitor_get_poll_interval(&val);
		return settings_save_one(ENV_MON_SETTINGS_KEY, &val, sizeof(val));
	case VC_PARAM_ACTION_LOAD:
		rc = env_settings_load_interval(&val);
		if (rc == -ENOENT) {
			return 0;
		}
		if (rc < 0) {
			return rc;
		}
		return env_monitor_set_poll_interval(val);
	case VC_PARAM_ACTION_FACTORY_RESET:
		(void)settings_delete(ENV_MON_SETTINGS_KEY);
		return env_monitor_set_poll_interval(
			CONFIG_ENV_MONITOR_DEFAULT_POLL_INTERVAL_S);
	default:
		return 0;
	}
}

VC_SYS_PARAM_HOOK_DEFINE(env_monitor_param_hook, env_monitor_on_param_action);
#endif /* CONFIG_ENV_MONITOR_SETTINGS */

/* ------------------------------------------------------------------ */
/* Module initialization                                               */
/* ------------------------------------------------------------------ */

static int env_monitor_init(void)
{
	static const struct k_work_queue_config wq_cfg = {
		.name = "env_monitor",
	};

#if defined(CONFIG_ENV_MONITOR_SETTINGS)
	if (settings_subsys_init() == 0) {
		uint16_t loaded_s;

		if (env_settings_load_interval(&loaded_s) == 0) {
			env_poll_interval_s = loaded_s;
		}
	}
#endif

	k_work_queue_init(&env_mon_wq);
	k_work_queue_start(&env_mon_wq, env_mon_wq_stack,
			   K_THREAD_STACK_SIZEOF(env_mon_wq_stack),
			   CONFIG_ENV_MONITOR_THREAD_PRIORITY, &wq_cfg);
	k_work_init_delayable(&env_mon_work, env_mon_work_handler);

	k_mutex_lock(&env_lock, K_FOREVER);
	env_wq_started = true;
	uint16_t interval_s = env_poll_interval_s;

	if (interval_s == 0U) {
		env_status_bits |= EXT_ENV_STATUS_PAUSED;
	}
	k_mutex_unlock(&env_lock);

	if (ext_env_dev == NULL) {
		LOG_WRN("CONFIG_ENV_MONITOR enabled without ext-env-sensor DT alias");
		return 0;
	}

	if (interval_s > 0U) {
		(void)k_work_schedule_for_queue(&env_mon_wq, &env_mon_work, K_NO_WAIT);
	}

	LOG_INF("initialized (poll=%us reprobe=%us fault_threshold=%u)",
		interval_s, CONFIG_ENV_MONITOR_REPROBE_INTERVAL_S,
		CONFIG_ENV_MONITOR_FAULT_THRESHOLD);
	return 0;
}

SYS_INIT(env_monitor_init, POST_KERNEL, 95);
