/*
 * Copyright (c) 2026 Jianwei
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <stdlib.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/devicetree.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/logging/log.h>

#include "voltage_control/vc_runtime.h"
#include "voltage_control/vc_controller.h"
#include "voltage_control/vc_param_hook.h"
#include "voltage_control/vc_storage.h"

#include "reg_store/reg_catalog.h"
#include "reg_store/reg_map.h"
#include "reg_store/reg_schema.h"

LOG_MODULE_REGISTER(vc_runtime, LOG_LEVEL_WRN);

#ifdef CONFIG_VC_SETTINGS_PERSISTENCE
#include <zephyr/settings/settings.h>
#endif

#if defined(CONFIG_WATCHDOG) && DT_NODE_EXISTS(DT_NODELABEL(iwdg)) && \
	DT_NODE_HAS_STATUS(DT_NODELABEL(iwdg), okay)
#include <zephyr/drivers/watchdog.h>
#define VC_HAS_HW_IWDG 1
#define VC_IWDG_TIMEOUT_MS 5000U
static const struct device *const vc_wdt_dev = DEVICE_DT_GET(DT_NODELABEL(iwdg));
static int vc_wdt_channel_id = -1;

static void vc_runtime_watchdog_init(void)
{
	struct wdt_timeout_cfg cfg = {
		.window.min = 0U,
		.window.max = VC_IWDG_TIMEOUT_MS,
		.callback = NULL,
		.flags = WDT_FLAG_RESET_SOC,
	};

	if (!device_is_ready(vc_wdt_dev)) {
		LOG_ERR("IWDG device not ready");
		return;
	}
	vc_wdt_channel_id = wdt_install_timeout(vc_wdt_dev, &cfg);
	if (vc_wdt_channel_id < 0) {
		LOG_ERR("IWDG install timeout failed: %d", vc_wdt_channel_id);
		return;
	}
	int ret = wdt_setup(vc_wdt_dev, WDT_OPT_PAUSE_HALTED_BY_DBG);

	if (ret < 0) {
		LOG_ERR("IWDG setup failed: %d", ret);
		vc_wdt_channel_id = -1;
	}
}

static void vc_runtime_watchdog_feed(void)
{
	if (vc_wdt_channel_id >= 0) {
		(void)wdt_feed(vc_wdt_dev, vc_wdt_channel_id);
	}
}
#else
#define VC_HAS_HW_IWDG 0
static inline void vc_runtime_watchdog_init(void) {}
static inline void vc_runtime_watchdog_feed(void) {}
#endif

K_KERNEL_STACK_DEFINE(vc_runtime_stack, CONFIG_VC_RUNTIME_THREAD_STACK_SIZE);

struct vc_runtime_work_item {
	struct vc_runtime_command command;
};

struct vc_runtime {
	struct vc_controller *ctrl;
	struct k_mutex lock;
	struct k_msgq command_queue;
	struct k_sem wake;
	struct k_thread thread;
	atomic_t stop_requested;
	char command_buffer[CONFIG_VC_RUNTIME_COMMAND_QUEUE_DEPTH *
			    sizeof(struct vc_runtime_work_item)];
};

static struct vc_runtime *catalog_runtime;

enum vc_catalog_lifecycle {
	VC_CATALOG_STOPPED,
	VC_CATALOG_STARTING,
	VC_CATALOG_RUNNING,
	VC_CATALOG_STOPPING,
};

static atomic_t catalog_lifecycle = ATOMIC_INIT(VC_CATALOG_STOPPED);
static atomic_t catalog_active_operations;
K_SEM_DEFINE(catalog_quiesced, 0, 1);

static const uint16_t vc_variant_id = CONFIG_VC_VARIANT_ID;
static const uint16_t vc_capability_flags =
	SYS_CAP_AUTOMATIC_MODE | SYS_CAP_CALIBRATION_MODE |
	(IS_ENABLED(CONFIG_SYS_STATUS_BOARD_ENV) ? SYS_CAP_ENV_SENSOR : 0U) |
	(IS_ENABLED(CONFIG_ENV_MONITOR) ? SYS_CAP_EXT_ENV_SENSOR : 0U);
static const uint16_t vc_supported_channels = VC_MAX_CHANNELS;
static const uint16_t vc_active_channel_mask =
	(uint16_t)((1UL << VC_MAX_CHANNELS) - 1UL);
static const int16_t vc_current_unit_exp = CONFIG_VC_CURRENT_UNIT_EXP;
static const uint16_t vc_board_hw_revision = CONFIG_VC_BOARD_HW_REVISION;
static const int16_t vc_voltage_unit_exp = CONFIG_VC_VOLTAGE_UNIT_EXP;

static void vc_catalog_release(void)
{
	if (atomic_dec(&catalog_active_operations) == 1 &&
	    atomic_get(&catalog_lifecycle) == VC_CATALOG_STOPPING) {
		k_sem_give(&catalog_quiesced);
	}
}

static struct vc_runtime *vc_catalog_acquire(void)
{
	struct vc_runtime *runtime;

	if (atomic_get(&catalog_lifecycle) != VC_CATALOG_RUNNING) {
		return NULL;
	}

	atomic_inc(&catalog_active_operations);
	if (atomic_get(&catalog_lifecycle) != VC_CATALOG_RUNNING) {
		vc_catalog_release();
		return NULL;
	}

	runtime = catalog_runtime;
	if (runtime == NULL) {
		vc_catalog_release();
	}
	return runtime;
}

static enum reg_status vc_status_to_reg(enum vc_status status)
{
	switch (status) {
	case VC_OK:
		return REG_OK;
	case VC_ERR_INVALID_VALUE:
	case VC_ERR_INVALID_COMMAND:
	case VC_ERR_UNSAFE_STATE:
		return REG_INVALID_VALUE;
	case VC_ERR_UNSUPPORTED_CHANNEL:
	case VC_ERR_UNSUPPORTED_CAPABILITY:
		return REG_UNSUPPORTED;
	case VC_ERR_STORAGE:
		return REG_IO_ERROR;
	default:
		return REG_BUSY;
	}
}

/* Per-register CH_CAP_* capability gates are single-sourced in
 * include/reg_store/vc_regs.def (evaluated via reg_vc_field_supported() in
 * include/reg_store/reg_schema.h). See docs/guide/channel-capability-model.md.
 */
static bool vc_catalog_supported(uint16_t field, uint16_t caps)
{
	return reg_vc_field_supported(field, caps);
}

static enum reg_status vc_catalog_read(const struct reg_descriptor *desc,
				       union reg_value *value)
{
	struct vc_runtime *runtime = vc_catalog_acquire();
	uint16_t field = (uint16_t)REG_ID_FIELD(desc->id);
	uint8_t channel = (uint8_t)REG_ID_INSTANCE(desc->id);
	bool global = REG_ID_MODULE(desc->id) == REG_MODULE_VOLTAGE_CONTROL &&
		      channel == REG_GLOBAL_INSTANCE;
	struct vc_controller *ctrl;
	struct vc_channel *ch = NULL;

	if (runtime == NULL) {
		return REG_BUSY;
	}
	if (value == NULL) {
		vc_catalog_release();
		return REG_INVALID_ARGUMENT;
	}

	ctrl = runtime->ctrl;
	if (REG_ID_MODULE(desc->id) == REG_MODULE_VOLTAGE_CONTROL && !global) {
		if (channel >= ctrl->channel_count) {
			vc_catalog_release();
			return REG_UNSUPPORTED;
		}
		ch = &ctrl->channels[channel];
		if (!vc_catalog_supported(field, ch->capabilities)) {
			vc_catalog_release();
			return REG_UNSUPPORTED;
		}
	}

	k_mutex_lock(&runtime->lock, K_FOREVER);
	memset(value, 0, sizeof(*value));

	if (global) {
		if (desc->value != NULL) {
			enum reg_status status = reg_read_bound_value(desc, value);

			k_mutex_unlock(&runtime->lock);
			vc_catalog_release();
			return status;
		}
		switch (field) {
		case REG_VC_GLOBAL_FIELD_ACTIVE_OPERATING_MODE:
			value->u16 = (uint16_t)ctrl->operating_mode;
			break;
		case REG_VC_GLOBAL_FIELD_STATUS: value->u16 = 0U; break;
		case REG_VC_GLOBAL_FIELD_FAULT_CAUSE: value->u16 = 0U; break;
		case REG_VC_GLOBAL_FIELD_CAL_WATCHDOG_REMAINING_S:
			value->u16 = (uint16_t)((ctrl->cal_watchdog_ms + 999U) / 1000U);
			break;
		case REG_VC_GLOBAL_FIELD_OPERATING_MODE:
			value->u16 = (uint16_t)ctrl->sys_cfg.operating_mode;
			break;
		case REG_VC_GLOBAL_FIELD_STARTUP_CHANNEL_POLICY:
			value->u16 = ctrl->sys_cfg.startup_channel_policy;
			break;
		default:
			k_mutex_unlock(&runtime->lock);
			vc_catalog_release();
			return REG_WRITE_ONLY;
		}
		k_mutex_unlock(&runtime->lock);
		vc_catalog_release();
		return REG_OK;
	}
	if (desc->value != NULL) {
		enum reg_status status = reg_read_bound_value(desc, value);

		k_mutex_unlock(&runtime->lock);
		vc_catalog_release();
		return status;
	}

	switch (field) {
	case REG_VC_FIELD_STATUS_BITS: value->u16 = ch->status_bits; break;
	case REG_VC_FIELD_ACTIVE_FAULT_CAUSE: value->u16 = ch->active_fault_cause; break;
	case REG_VC_FIELD_FAULT_HISTORY_CAUSE: value->u16 = ch->fault_history_cause; break;
	case REG_VC_FIELD_LAST_PROT_OUT_ACTION:
		value->u16 = (uint16_t)ch->last_protection_output_action; break;
	case REG_VC_FIELD_AUTO_RETRY_COUNT:
		value->u16 = vc_channel_get_active_retry_count(ch); break;
	case REG_VC_FIELD_AUTO_COOLDOWN_REMAINING:
		value->u16 = (uint16_t)(ch->cooldown_remaining_ms / 1000U); break;
	case REG_VC_FIELD_LAST_FAULT_TIMESTAMP: value->u32 = ch->last_fault_timestamp; break;
	case REG_VC_FIELD_OPER_TARGET_VOLTAGE:
		value->s32 = ch->operational_target_voltage; break;
	case REG_VC_FIELD_CAPABILITY_FLAGS: value->u16 = ch->capabilities; break;
	case REG_VC_FIELD_MEASURED_VOLTAGE: value->s32 = ch->measured_voltage; break;
	case REG_VC_FIELD_MEASURED_CURRENT: value->s32 = ch->measured_current; break;
	case REG_VC_FIELD_RAW_ADC_VOLTAGE:
	case REG_VC_FIELD_RAW_ADC_CURRENT:
		if (ch->meas != NULL) {
			int32_t raw_voltage, raw_current;
			uint32_t voltage_ts, current_ts;

			vc_channel_buffer_read(ch->meas, &raw_voltage, &voltage_ts,
					       &raw_current, &current_ts);
			ARG_UNUSED(voltage_ts);
			ARG_UNUSED(current_ts);
			if (field == REG_VC_FIELD_RAW_ADC_VOLTAGE) {
				value->s32 = raw_voltage;
			} else {
				value->s32 = raw_current;
			}
		} else if (field == REG_VC_FIELD_RAW_ADC_VOLTAGE) {
			value->s32 = ch->raw_adc_voltage;
		} else {
			value->s32 = ch->raw_adc_current;
		}
		break;
	case REG_VC_FIELD_CFG_TARGET_VOLTAGE:
		value->s32 = ch->config.configured_target_voltage; break;
	case REG_VC_FIELD_CFG_OUTPUT_ENABLED:
		value->u16 = ch->config.configured_output_enabled ? 1U : 0U; break;
	case REG_VC_FIELD_RAMP_UP_STEP: value->u32 = ch->config.ramp_up_step; break;
	case REG_VC_FIELD_RAMP_UP_INTERVAL: value->u16 = ch->config.ramp_up_interval; break;
	case REG_VC_FIELD_RAMP_DOWN_STEP: value->u32 = ch->config.ramp_down_step; break;
	case REG_VC_FIELD_RAMP_DOWN_INTERVAL: value->u16 = ch->config.ramp_down_interval; break;
	case REG_VC_FIELD_RECOVERY_POLICY_MODE:
		value->u16 = (uint16_t)ch->config.recovery_policy_mode; break;
	case REG_VC_FIELD_AUTO_RETRY_DELAY: value->u16 = ch->config.auto_retry_delay; break;
	case REG_VC_FIELD_AUTO_RETRY_MAX_COUNT:
		value->u16 = ch->config.auto_retry_max_count; break;
	case REG_VC_FIELD_AUTO_RETRY_WINDOW: value->u16 = ch->config.auto_retry_window; break;
	case REG_VC_FIELD_CURRENT_SAFE_BAND_PCT:
		value->u16 = ch->config.current_safe_band_pct; break;
	case REG_VC_FIELD_CURRENT_PROTECTION_MODE:
		value->u16 = (uint16_t)ch->config.current_protection_mode; break;
	case REG_VC_FIELD_CURRENT_PROT_OUT_ACTION:
		value->u16 = (uint16_t)ch->config.current_protection_output_action; break;
	case REG_VC_FIELD_CURRENT_LIMIT_THRESHOLD:
		value->s32 = ch->config.current_limit_threshold; break;
	case REG_VC_FIELD_AUTO_DERATE_STEP: value->u32 = ch->config.auto_derate_step; break;
	case REG_VC_FIELD_OUTPUT_CAL_K: value->u32 = ch->cal_config.output_calib_k; break;
	case REG_VC_FIELD_OUTPUT_CAL_B: value->s32 = ch->cal_config.output_calib_b; break;
	case REG_VC_FIELD_MEASURED_V_CAL_K:
		value->u32 = ch->cal_config.measured_voltage_calib_k; break;
	case REG_VC_FIELD_MEASURED_V_CAL_B:
		value->s32 = ch->cal_config.measured_voltage_calib_b; break;
	case REG_VC_FIELD_MEASURED_I_CAL_K:
		value->u32 = ch->cal_config.measured_current_calib_k; break;
	case REG_VC_FIELD_MEASURED_I_CAL_B:
		value->s32 = ch->cal_config.measured_current_calib_b; break;
	case REG_VC_FIELD_OUTPUT_CAL_K_EXP:
		value->s16 = ch->cal_config.output_calib_k_exp; break;
	case REG_VC_FIELD_MEASURED_V_CAL_K_EXP:
		value->s16 = ch->cal_config.measured_voltage_calib_k_exp; break;
	case REG_VC_FIELD_MEASURED_I_CAL_K_EXP:
		value->s16 = ch->cal_config.measured_current_calib_k_exp; break;
	case REG_VC_FIELD_CAL_OUTPUT_ENABLE: value->u16 = ch->cal_output_enabled; break;
	case REG_VC_FIELD_CAL_DAC_CODE: value->u16 = ch->raw_dac_readback; break;
	default:
		k_mutex_unlock(&runtime->lock);
		vc_catalog_release();
		return REG_WRITE_ONLY;
	}

	k_mutex_unlock(&runtime->lock);
	vc_catalog_release();
	return REG_OK;
}

static bool vc_catalog_field(uint16_t field, enum vc_config_field *out)
{
	switch (field) {
	case REG_VC_FIELD_CFG_TARGET_VOLTAGE: *out = VC_FIELD_CONFIGURED_TARGET_VOLTAGE; break;
	case REG_VC_FIELD_CFG_OUTPUT_ENABLED: *out = VC_FIELD_CONFIGURED_OUTPUT_ENABLED; break;
	case REG_VC_FIELD_RAMP_UP_STEP: *out = VC_FIELD_RAMP_UP_STEP; break;
	case REG_VC_FIELD_RAMP_UP_INTERVAL: *out = VC_FIELD_RAMP_UP_INTERVAL; break;
	case REG_VC_FIELD_RAMP_DOWN_STEP: *out = VC_FIELD_RAMP_DOWN_STEP; break;
	case REG_VC_FIELD_RAMP_DOWN_INTERVAL: *out = VC_FIELD_RAMP_DOWN_INTERVAL; break;
	case REG_VC_FIELD_RECOVERY_POLICY_MODE: *out = VC_FIELD_RECOVERY_POLICY_MODE; break;
	case REG_VC_FIELD_AUTO_RETRY_DELAY: *out = VC_FIELD_AUTO_RETRY_DELAY; break;
	case REG_VC_FIELD_AUTO_RETRY_MAX_COUNT: *out = VC_FIELD_AUTO_RETRY_MAX_COUNT; break;
	case REG_VC_FIELD_AUTO_RETRY_WINDOW: *out = VC_FIELD_AUTO_RETRY_WINDOW; break;
	case REG_VC_FIELD_CURRENT_SAFE_BAND_PCT: *out = VC_FIELD_CURRENT_SAFE_BAND_PCT; break;
	case REG_VC_FIELD_CURRENT_PROTECTION_MODE: *out = VC_FIELD_CURRENT_PROTECTION_MODE; break;
	case REG_VC_FIELD_CURRENT_PROT_OUT_ACTION: *out = VC_FIELD_CURRENT_PROT_OUT_ACTION; break;
	case REG_VC_FIELD_CURRENT_LIMIT_THRESHOLD: *out = VC_FIELD_CURRENT_LIMIT_THRESHOLD; break;
	case REG_VC_FIELD_AUTO_DERATE_STEP: *out = VC_FIELD_AUTO_DERATE_STEP; break;
	default: return false;
	}
	return true;
}

static bool vc_catalog_cal_field(uint16_t field, enum vc_cal_field *out)
{
	switch (field) {
	case REG_VC_FIELD_OUTPUT_CAL_K: *out = VC_CAL_FIELD_OUTPUT_K; break;
	case REG_VC_FIELD_OUTPUT_CAL_B: *out = VC_CAL_FIELD_OUTPUT_B; break;
	case REG_VC_FIELD_MEASURED_V_CAL_K: *out = VC_CAL_FIELD_MEASURED_V_K; break;
	case REG_VC_FIELD_MEASURED_V_CAL_B: *out = VC_CAL_FIELD_MEASURED_V_B; break;
	case REG_VC_FIELD_MEASURED_I_CAL_K: *out = VC_CAL_FIELD_MEASURED_I_K; break;
	case REG_VC_FIELD_MEASURED_I_CAL_B: *out = VC_CAL_FIELD_MEASURED_I_B; break;
	case REG_VC_FIELD_OUTPUT_CAL_K_EXP: *out = VC_CAL_FIELD_OUTPUT_K_EXP; break;
	case REG_VC_FIELD_MEASURED_V_CAL_K_EXP: *out = VC_CAL_FIELD_MEASURED_V_K_EXP; break;
	case REG_VC_FIELD_MEASURED_I_CAL_K_EXP: *out = VC_CAL_FIELD_MEASURED_I_K_EXP; break;
	default: return false;
	}
	return true;
}

static uint32_t reg_value_to_u32(const struct reg_descriptor *desc,
				 union reg_value value)
{
	switch (desc->type) {
	case REG_S32: return (uint32_t)value.s32;
	case REG_U32: return value.u32;
	case REG_S16: return (uint32_t)(int32_t)value.s16;
	default:      return (uint32_t)value.u16;
	}
}

static enum reg_status vc_catalog_write(const struct reg_descriptor *desc,
					union reg_value value,
					k_timeout_t timeout)
{
	struct vc_runtime *runtime = vc_catalog_acquire();
	uint16_t field = (uint16_t)REG_ID_FIELD(desc->id);
	uint8_t channel = (uint8_t)REG_ID_INSTANCE(desc->id);
	bool global = REG_ID_MODULE(desc->id) == REG_MODULE_VOLTAGE_CONTROL &&
		      channel == REG_GLOBAL_INSTANCE;
	struct vc_runtime_command cmd = { .channel = channel };
	enum vc_config_field config_field;
	enum vc_cal_field cal_field;

	if (runtime == NULL) {
		return REG_BUSY;
	}
	if (REG_ID_MODULE(desc->id) == REG_MODULE_VOLTAGE_CONTROL && !global) {
		if (channel >= runtime->ctrl->channel_count ||
		    !vc_catalog_supported(field,
			 runtime->ctrl->channels[channel].capabilities)) {
			vc_catalog_release();
			return REG_UNSUPPORTED;
		}
	}

#define VC_CATALOG_WRITE_RETURN(expr_) do { \
	enum reg_status status_ = (expr_); \
	vc_catalog_release(); \
	return status_; \
} while (false)

	if (global) {
		if (field == REG_VC_GLOBAL_FIELD_OPERATING_MODE) {
			VC_CATALOG_WRITE_RETURN(vc_status_to_reg(
				vc_runtime_set_operating_mode(runtime,
					(enum vc_operating_mode)value.u16, timeout)));
		}
		if (field == REG_VC_GLOBAL_FIELD_STARTUP_CHANNEL_POLICY) {
			VC_CATALOG_WRITE_RETURN(vc_status_to_reg(
				vc_runtime_set_system_field(runtime,
					VC_FIELD_STARTUP_CHANNEL_POLICY,
					value.u16, timeout)));
		}
		if (field == REG_VC_GLOBAL_FIELD_PARAM_ACTION) {
			struct vc_runtime_command global_cmd = {
				.type = VC_RUNTIME_CMD_SYSTEM_PARAM_ACTION,
				.payload.param_action =
					(enum vc_param_action)value.u16,
			};
			VC_CATALOG_WRITE_RETURN(vc_status_to_reg(
				vc_runtime_submit_command(runtime, &global_cmd, timeout)));
		}
		if (field == REG_VC_GLOBAL_FIELD_CAL_UNLOCK) {
			struct vc_runtime_command global_cmd = {
				.type = VC_RUNTIME_CMD_CALIBRATION_UNLOCK,
				.payload.calibration_unlock_value = value.u16,
			};
			VC_CATALOG_WRITE_RETURN(vc_status_to_reg(
				vc_runtime_submit_command(runtime, &global_cmd, timeout)));
		}
		if (field == REG_VC_GLOBAL_FIELD_CAL_EXIT) {
			if (value.u16 != 1U) {
				VC_CATALOG_WRITE_RETURN(REG_INVALID_VALUE);
			}
			struct vc_runtime_command global_cmd = {
				.type = VC_RUNTIME_CMD_CALIBRATION_EXIT,
			};
			VC_CATALOG_WRITE_RETURN(vc_status_to_reg(
				vc_runtime_submit_command(runtime, &global_cmd, timeout)));
		}
		VC_CATALOG_WRITE_RETURN(REG_UNSUPPORTED);
	}

	if (vc_catalog_field(field, &config_field)) {
		VC_CATALOG_WRITE_RETURN(vc_status_to_reg(
			vc_runtime_set_channel_field(runtime, channel, config_field,
				reg_value_to_u32(desc, value), timeout)));
	}
	if (vc_catalog_cal_field(field, &cal_field)) {
		VC_CATALOG_WRITE_RETURN(vc_status_to_reg(
			vc_runtime_set_channel_cal_field(runtime, channel, cal_field,
				reg_value_to_u32(desc, value), timeout)));
	}

	switch (field) {
	case REG_VC_FIELD_OUTPUT_ACTION:
		cmd.type = VC_RUNTIME_CMD_OUTPUT_ACTION;
		cmd.payload.output_action = (enum vc_output_action)value.u16;
		break;
	case REG_VC_FIELD_FAULT_CMD:
		cmd.type = VC_RUNTIME_CMD_FAULT_COMMAND;
		cmd.payload.fault_command = (enum vc_channel_fault_command)value.u16;
		break;
	case REG_VC_FIELD_PARAM_ACTION:
		cmd.type = VC_RUNTIME_CMD_CHANNEL_PARAM_ACTION;
		cmd.payload.param_action = (enum vc_param_action)value.u16;
		break;
	case REG_VC_FIELD_CAL_OUTPUT_ENABLE:
		if (value.u16 > 1U) {
			VC_CATALOG_WRITE_RETURN(REG_INVALID_VALUE);
		}
		cmd.type = VC_RUNTIME_CMD_CALIBRATION_OUTPUT_ENABLE;
		cmd.payload.calibration_output_enable = value.u16 != 0U;
		break;
	case REG_VC_FIELD_CAL_DAC_CODE:
		cmd.type = VC_RUNTIME_CMD_CALIBRATION_RAW_DAC;
		cmd.payload.calibration_raw_dac = value.u16;
		break;
	case REG_VC_FIELD_CAL_SAMPLE_CMD:
		if (value.u16 == CAL_COMMAND_NONE) {
			VC_CATALOG_WRITE_RETURN(REG_OK);
		}
		if (value.u16 != CAL_COMMAND_EXECUTE) {
			VC_CATALOG_WRITE_RETURN(REG_INVALID_VALUE);
		}
		cmd.type = VC_RUNTIME_CMD_CALIBRATION_SAMPLE;
		break;
	case REG_VC_FIELD_CAL_COMMIT_CMD:
		if (value.u16 == CAL_COMMAND_NONE) {
			VC_CATALOG_WRITE_RETURN(REG_OK);
		}
		if (value.u16 != CAL_COMMAND_EXECUTE) {
			VC_CATALOG_WRITE_RETURN(REG_INVALID_VALUE);
		}
		cmd.type = VC_RUNTIME_CMD_CALIBRATION_COMMIT;
		break;
	default:
		VC_CATALOG_WRITE_RETURN(REG_UNSUPPORTED);
	}

	VC_CATALOG_WRITE_RETURN(vc_status_to_reg(
		vc_runtime_submit_command(runtime, &cmd, timeout)));
#undef VC_CATALOG_WRITE_RETURN
}

static const struct reg_owner vc_catalog_owner = {
	.read = vc_catalog_read,
	.write = vc_catalog_write,
};

#define VC_CONTROLLER_NODE DT_NODELABEL(vc_controller)
#define VC_REGS_PER_CHANNEL REG_VC_ORD_COUNT

BUILD_ASSERT(DT_CHILD_NUM_STATUS_OKAY(VC_CONTROLLER_NODE) <=
	     VC_PROTOCOL_MAX_CHANNELS,
	     "VC channel count exceeds protocol limit");

#define VC_ASSERT_CONTIGUOUS_CHANNEL(node_id) \
	BUILD_ASSERT(DT_REG_ADDR(node_id) == DT_NODE_CHILD_IDX(node_id), \
		     "VC channel reg values must be contiguous from zero");
DT_FOREACH_CHILD_STATUS_OKAY(VC_CONTROLLER_NODE, VC_ASSERT_CONTIGUOUS_CHANNEL)
#undef VC_ASSERT_CONTIGUOUS_CHANNEL

#define VC_CH(node_id) \
	(vc_controller_canonical_state.channels[DT_REG_ADDR(node_id)])
#define VC_VALUE_STATUS_BITS(node_id) (&VC_CH(node_id).status_bits)
#define VC_VALUE_ACTIVE_FAULT_CAUSE(node_id) (&VC_CH(node_id).active_fault_cause)
#define VC_VALUE_FAULT_HISTORY_CAUSE(node_id) (&VC_CH(node_id).fault_history_cause)
#define VC_VALUE_LAST_PROT_OUT_ACTION(node_id) NULL
#define VC_VALUE_AUTO_RETRY_COUNT(node_id) NULL
#define VC_VALUE_AUTO_COOLDOWN_REMAINING(node_id) NULL
#define VC_VALUE_LAST_FAULT_TIMESTAMP(node_id) (&VC_CH(node_id).last_fault_timestamp)
#define VC_VALUE_OPER_TARGET_VOLTAGE(node_id) (&VC_CH(node_id).operational_target_voltage)
#define VC_VALUE_CAPABILITY_FLAGS(node_id) (&VC_CH(node_id).capabilities)
#define VC_VALUE_MEASURED_VOLTAGE(node_id) (&VC_CH(node_id).measured_voltage)
#define VC_VALUE_MEASURED_CURRENT(node_id) (&VC_CH(node_id).measured_current)
#define VC_VALUE_RAW_ADC_VOLTAGE(node_id) NULL
#define VC_VALUE_RAW_ADC_CURRENT(node_id) NULL
#define VC_VALUE_OUTPUT_ACTION(node_id) NULL
#define VC_VALUE_FAULT_CMD(node_id) NULL
#define VC_VALUE_PARAM_ACTION(node_id) NULL
#define VC_VALUE_CFG_TARGET_VOLTAGE(node_id) \
	(&VC_CH(node_id).config.configured_target_voltage)
#define VC_VALUE_CFG_OUTPUT_ENABLED(node_id) NULL
#define VC_VALUE_RAMP_UP_STEP(node_id) (&VC_CH(node_id).config.ramp_up_step)
#define VC_VALUE_RAMP_UP_INTERVAL(node_id) (&VC_CH(node_id).config.ramp_up_interval)
#define VC_VALUE_RAMP_DOWN_STEP(node_id) (&VC_CH(node_id).config.ramp_down_step)
#define VC_VALUE_RAMP_DOWN_INTERVAL(node_id) \
	(&VC_CH(node_id).config.ramp_down_interval)
#define VC_VALUE_RECOVERY_POLICY_MODE(node_id) NULL
#define VC_VALUE_AUTO_RETRY_DELAY(node_id) (&VC_CH(node_id).config.auto_retry_delay)
#define VC_VALUE_AUTO_RETRY_MAX_COUNT(node_id) \
	(&VC_CH(node_id).config.auto_retry_max_count)
#define VC_VALUE_AUTO_RETRY_WINDOW(node_id) (&VC_CH(node_id).config.auto_retry_window)
#define VC_VALUE_CURRENT_SAFE_BAND_PCT(node_id) \
	(&VC_CH(node_id).config.current_safe_band_pct)
#define VC_VALUE_CURRENT_PROTECTION_MODE(node_id) NULL
#define VC_VALUE_CURRENT_PROT_OUT_ACTION(node_id) NULL
#define VC_VALUE_CURRENT_LIMIT_THRESHOLD(node_id) \
	(&VC_CH(node_id).config.current_limit_threshold)
#define VC_VALUE_AUTO_DERATE_STEP(node_id) (&VC_CH(node_id).config.auto_derate_step)
#define VC_VALUE_OUTPUT_CAL_K(node_id) (&VC_CH(node_id).cal_config.output_calib_k)
#define VC_VALUE_OUTPUT_CAL_B(node_id) (&VC_CH(node_id).cal_config.output_calib_b)
#define VC_VALUE_MEASURED_V_CAL_K(node_id) \
	(&VC_CH(node_id).cal_config.measured_voltage_calib_k)
#define VC_VALUE_MEASURED_V_CAL_B(node_id) \
	(&VC_CH(node_id).cal_config.measured_voltage_calib_b)
#define VC_VALUE_MEASURED_I_CAL_K(node_id) \
	(&VC_CH(node_id).cal_config.measured_current_calib_k)
#define VC_VALUE_MEASURED_I_CAL_B(node_id) \
	(&VC_CH(node_id).cal_config.measured_current_calib_b)
#define VC_VALUE_OUTPUT_CAL_K_EXP(node_id) \
	(&VC_CH(node_id).cal_config.output_calib_k_exp)
#define VC_VALUE_MEASURED_V_CAL_K_EXP(node_id) \
	(&VC_CH(node_id).cal_config.measured_voltage_calib_k_exp)
#define VC_VALUE_MEASURED_I_CAL_K_EXP(node_id) \
	(&VC_CH(node_id).cal_config.measured_current_calib_k_exp)
#define VC_VALUE_CAL_OUTPUT_ENABLE(node_id) (&VC_CH(node_id).cal_output_enabled)
#define VC_VALUE_CAL_DAC_CODE(node_id) (&VC_CH(node_id).raw_dac_readback)
#define VC_VALUE_CAL_SAMPLE_CMD(node_id) NULL
#define VC_VALUE_CAL_COMMIT_CMD(node_id) NULL

#define VC_CH_DESC_SYM_PASTE(ch, field_) vc_ch_reg_##ch##_##field_
#define VC_CH_DESC_SYM(ch, field_) VC_CH_DESC_SYM_PASTE(ch, field_)

#define VC_NODE_DESCRIPTOR(node_id, field_, semantic_field_, reg_type_, reg_access_, reg_category_) \
	static REG_DESCRIPTOR_DEFINE_ID( \
		VC_CH_DESC_SYM(DT_REG_ADDR(node_id), field_), \
		REG_MODULE_VOLTAGE_CONTROL, DT_REG_ADDR(node_id), semantic_field_, \
		reg_type_, reg_access_, reg_category_, \
		VC_VALUE_##field_(node_id), &vc_catalog_owner);

#define VC_REG16(field_, semantic_field_, type_, access_, category_, cap_gate_) \
	DT_FOREACH_CHILD_STATUS_OKAY_VARGS(VC_CONTROLLER_NODE, VC_NODE_DESCRIPTOR, \
					   field_, semantic_field_, REG_##type_, \
					   REG_##access_, REG_##category_)
#define VC_REG32 VC_REG16
#include "reg_store/vc_regs.def"
#undef VC_REG16
#undef VC_REG32
#undef VC_NODE_DESCRIPTOR

#define VC_NODE_HANDLE_PTR(node_id, field_) \
	&VC_CH_DESC_SYM(DT_REG_ADDR(node_id), field_),
#define VC_REG16(field_, semantic_field_, type_, access_, category_, cap_gate_) \
	DT_FOREACH_CHILD_STATUS_OKAY_VARGS(VC_CONTROLLER_NODE, VC_NODE_HANDLE_PTR, field_)
#define VC_REG32 VC_REG16
static const reg_handle_t vc_catalog_channel_handles[
	DT_CHILD_NUM_STATUS_OKAY(VC_CONTROLLER_NODE) * VC_REGS_PER_CHANNEL] = {
#include "reg_store/vc_regs.def"
};
#undef VC_REG16
#undef VC_REG32
#undef VC_NODE_HANDLE_PTR

#define VC_GLOBAL_VALUE_VARIANT_ID (&vc_variant_id)
#define VC_GLOBAL_VALUE_CAPABILITY_FLAGS (&vc_capability_flags)
#define VC_GLOBAL_VALUE_SUPPORTED_CHANNELS (&vc_supported_channels)
#define VC_GLOBAL_VALUE_ACTIVE_CHANNEL_MASK (&vc_active_channel_mask)
#define VC_GLOBAL_VALUE_CURRENT_UNIT_EXP (&vc_current_unit_exp)
#define VC_GLOBAL_VALUE_BOARD_HW_REVISION (&vc_board_hw_revision)
#define VC_GLOBAL_VALUE_VOLTAGE_UNIT_EXP (&vc_voltage_unit_exp)
#define VC_GLOBAL_VALUE_ACTIVE_OPERATING_MODE NULL
#define VC_GLOBAL_VALUE_STATUS NULL
#define VC_GLOBAL_VALUE_FAULT_CAUSE NULL
#define VC_GLOBAL_VALUE_OPERATING_MODE NULL
#define VC_GLOBAL_VALUE_STARTUP_CHANNEL_POLICY \
	(&vc_controller_canonical_state.sys_cfg.startup_channel_policy)
#define VC_GLOBAL_VALUE_PARAM_ACTION NULL
#define VC_GLOBAL_VALUE_CAL_UNLOCK NULL
#define VC_GLOBAL_VALUE_CAL_EXIT NULL
#define VC_GLOBAL_VALUE_CAL_WATCHDOG_REMAINING_S NULL

#define VC_GLOBAL_DESC_INIT(field_, reg_type_, reg_access_, reg_category_) { \
	.id = REG_VC_GLOBAL_ID(REG_VC_GLOBAL_FIELD_##field_), \
	.type = (reg_type_), .access = (reg_access_), \
	.category = (reg_category_), .value = (void *)VC_GLOBAL_VALUE_##field_, \
	.owner = &vc_catalog_owner, \
}
#define VC_GLOBAL_REG(field_, semantic_field_, type_, access_, category_) \
	VC_GLOBAL_DESC_INIT(field_, REG_##type_, REG_##access_, REG_##category_),
const TYPE_SECTION_ITERABLE(
	struct reg_descriptor,
	vc_catalog_global_regs[REG_VC_GLOBAL_ORD_COUNT],
	reg_descriptor,
	REG_SORT_KEY(REG_MODULE_VOLTAGE_CONTROL, REG_GLOBAL_INSTANCE, 0x0001)) = {
#include "reg_store/vc_global_regs.def"
};
#undef VC_GLOBAL_REG
#undef VC_GLOBAL_DESC_INIT

reg_handle_t reg_vc_channel_handle(uint8_t channel,
				   enum reg_vc_ordinal ordinal)
{
	if (channel >= VC_MAX_CHANNELS || ordinal >= REG_VC_ORD_COUNT) {
		return NULL;
	}

	return vc_catalog_channel_handles[ordinal * VC_MAX_CHANNELS + channel];
}

reg_handle_t reg_vc_global_handle(enum reg_vc_global_ordinal ordinal)
{
	if (ordinal >= REG_VC_GLOBAL_ORD_COUNT) {
		return NULL;
	}

	return &vc_catalog_global_regs[ordinal];
}

/* vc cal sample is documented as blocking: a calibration cycle is
 * "write new DAC code, then sample" and the caller needs the measurement
 * that resulted from the code just written, not whatever stale reading
 * the free-running ADC loop last happened to publish. Wait for the
 * channel's measurement buffer to advance past its pre-call timestamp
 * (bounded by CONFIG_VC_CAL_SAMPLE_TIMEOUT_MS) before handing off to
 * vc_controller_channel_cal_sample() to latch the result.
 */
static enum vc_status vc_runtime_cal_sample_fresh(struct vc_runtime *runtime,
						   uint8_t ch_idx)
{
	struct vc_controller *ctrl = runtime->ctrl;

	if (ch_idx >= ctrl->channel_count) {
		return VC_ERR_UNSUPPORTED_CHANNEL;
	}
	if (ctrl->operating_mode != VC_OPERATING_MODE_CALIBRATION) {
		return VC_ERR_INVALID_COMMAND;
	}

	struct vc_channel *channel = &ctrl->channels[ch_idx];

	if (channel->meas != NULL) {
		bool want_voltage = (channel->capabilities & CH_CAP_VOLTAGE_MEASUREMENT) != 0;
		bool want_current = (channel->capabilities & CH_CAP_CURRENT_MEASUREMENT) != 0;
		int32_t raw_voltage, raw_current;
		uint32_t voltage_ts_before, current_ts_before, voltage_ts, current_ts;
		int64_t deadline = k_uptime_get() + CONFIG_VC_CAL_SAMPLE_TIMEOUT_MS;

		vc_channel_buffer_read(channel->meas, &raw_voltage, &voltage_ts_before,
				       &raw_current, &current_ts_before);

		/*
		 * If a measurement kind has never been published
		 * (timestamp still at init value 0), don't require
		 * it — the hardware may genuinely read 0 (e.g. no
		 * load on current sense).  Only wait for kinds that
		 * have produced at least one valid reading.
		 */
		if (current_ts_before == 0) {
			want_current = false;
		}
		if (voltage_ts_before == 0) {
			want_voltage = false;
		}

		for (;;) {
			vc_channel_buffer_read(channel->meas, &raw_voltage, &voltage_ts,
					       &raw_current, &current_ts);

			bool voltage_fresh = !want_voltage || voltage_ts != voltage_ts_before;
			bool current_fresh = !want_current || current_ts != current_ts_before;

			if (voltage_fresh && current_fresh) {
				break;
			}

			int64_t remaining = deadline - k_uptime_get();

			if (remaining <= 0) {
				LOG_WRN("ch%d cal sample timed out waiting for a fresh ADC reading",
					ch_idx);
				break;
			}
			k_sem_take(&runtime->wake, K_MSEC(MIN(remaining, 500)));
			vc_runtime_watchdog_feed();
		}
	}

	return vc_controller_channel_cal_sample(ctrl, ch_idx);
}

static enum vc_status vc_runtime_dispatch_command(struct vc_runtime *runtime,
						  const struct vc_runtime_command *cmd)
{
	struct vc_controller *ctrl = runtime->ctrl;

	switch (cmd->type) {
	case VC_RUNTIME_CMD_SET_OPERATING_MODE:
		return vc_controller_set_operating_mode(ctrl,
							cmd->payload.operating_mode);
	case VC_RUNTIME_CMD_OUTPUT_ACTION:
		return vc_controller_channel_output_action(ctrl, cmd->channel,
							   cmd->payload.output_action);
	case VC_RUNTIME_CMD_FAULT_COMMAND:
		return vc_controller_channel_fault_command(ctrl, cmd->channel,
							   cmd->payload.fault_command);
	case VC_RUNTIME_CMD_CALIBRATION_UNLOCK:
		return vc_controller_calibration_unlock(ctrl,
						       cmd->payload.calibration_unlock_value);
	case VC_RUNTIME_CMD_CALIBRATION_OUTPUT_ENABLE:
		return vc_controller_channel_cal_output_enable(ctrl, cmd->channel,
							      cmd->payload.calibration_output_enable);
	case VC_RUNTIME_CMD_CALIBRATION_RAW_DAC:
		return vc_controller_channel_cal_raw_dac(ctrl, cmd->channel,
							 cmd->payload.calibration_raw_dac);
	case VC_RUNTIME_CMD_CALIBRATION_SAMPLE:
		return vc_runtime_cal_sample_fresh(runtime, cmd->channel);
	case VC_RUNTIME_CMD_CALIBRATION_COMMIT:
		return vc_controller_channel_cal_commit(ctrl, cmd->channel);
	case VC_RUNTIME_CMD_CALIBRATION_EXIT:
		return vc_controller_cal_exit(ctrl);
	case VC_RUNTIME_CMD_SYSTEM_PARAM_ACTION: {
		enum vc_status st = vc_controller_system_param_action(
			ctrl, cmd->payload.param_action);

		if (st == VC_OK) {
			STRUCT_SECTION_FOREACH(vc_sys_param_hook, hook) {
				if (hook->on_action != NULL &&
				    hook->on_action(cmd->payload.param_action) < 0) {
					st = VC_ERR_STORAGE;
				}
			}
		}
		return st;
	}
	case VC_RUNTIME_CMD_CHANNEL_PARAM_ACTION:
		return vc_controller_channel_param_action(ctrl, cmd->channel,
							  cmd->payload.param_action);
	case VC_RUNTIME_CMD_SET_SYSTEM_FIELD:
		return vc_controller_set_system_field(ctrl,
						     cmd->payload.field_write.field,
						     cmd->payload.field_write.value);
	case VC_RUNTIME_CMD_SET_CHANNEL_FIELD:
		return vc_controller_channel_set_field(ctrl, cmd->channel,
						      cmd->payload.field_write.field,
						      cmd->payload.field_write.value);
	case VC_RUNTIME_CMD_SET_CHANNEL_CAL_FIELD:
		return vc_controller_channel_set_cal_field(ctrl, cmd->channel,
							   cmd->payload.cal_field_write.field,
							   cmd->payload.cal_field_write.value);
	default:
		return VC_ERR_INVALID_COMMAND;
	}
}

static void runtime_wake(void *user_data)
{
	struct vc_runtime *runtime = user_data;

	k_sem_give(&runtime->wake);
}

static void vc_runtime_worker(void *p1, void *p2, void *p3)
{
	struct vc_runtime *runtime = p1;
	struct vc_runtime_work_item work;
	uint32_t last_tick = k_uptime_get_32();

	ARG_UNUSED(p2);
	ARG_UNUSED(p3);

	vc_runtime_watchdog_init();

	while (atomic_get(&runtime->stop_requested) == 0) {
		k_sem_take(&runtime->wake,
			   K_MSEC(CONFIG_VC_RUNTIME_TICK_INTERVAL_MS));
		vc_runtime_watchdog_feed();

		while (k_msgq_get(&runtime->command_queue, &work, K_NO_WAIT) == 0) {
			enum vc_status result;

			k_mutex_lock(&runtime->lock, K_FOREVER);
			result = vc_runtime_dispatch_command(runtime, &work.command);
			k_mutex_unlock(&runtime->lock);

			if (work.command.result != NULL) {
				*work.command.result = result;
			}
			if (work.command.result_sem != NULL) {
				k_sem_give(work.command.result_sem);
			}
		}

		uint32_t now = k_uptime_get_32();
		uint32_t dt_ms = now - last_tick;

		last_tick = now;

		k_mutex_lock(&runtime->lock, K_FOREVER);
		vc_controller_tick(runtime->ctrl, dt_ms);
		k_mutex_unlock(&runtime->lock);

	}
}

static void vc_runtime_auto_load(struct vc_runtime *runtime)
{
#ifdef CONFIG_VC_SETTINGS_PERSISTENCE
	struct vc_controller *ctrl = runtime->ctrl;

	vc_controller_set_storage_backend(ctrl, &vc_settings_storage);
	settings_subsys_init();

	/* Phase 1: read system config for startup_channel_policy; do not apply yet
	 * (operating mode side effects — output enable — must fire after channel
	 * configs are populated with correct targets). */
	struct vc_system_config sys_cfg;

	vc_controller_get_system_config(ctrl, &sys_cfg);
	(void)ctrl->storage->load_system_config(&sys_cfg);

	/* Phase 2: load channel op-config per startup policy; cal always from NVS.
	 * FACTORY_RESET op-action already loads cal from NVS internally. */
	size_t count = vc_controller_channel_count(ctrl);
	enum vc_param_action op_action = sys_cfg.startup_channel_policy
					     ? VC_PARAM_ACTION_FACTORY_RESET
					     : VC_PARAM_ACTION_LOAD;

	for (uint8_t ch = 0; ch < count; ch++) {
		(void)vc_controller_channel_param_action(ctrl, ch, op_action);
	}

	/* Phase 3: apply system config — AUTO mode now auto-enables channels
	 * whose targets were populated in phase 2. */
	(void)vc_controller_set_system_config(ctrl, &sys_cfg);
#else
	ARG_UNUSED(runtime);
#endif
}

struct vc_runtime *vc_runtime_create_static(void)
{
	static struct vc_runtime runtime;
	struct vc_controller *ctrl;
	k_tid_t tid;

	if (!atomic_cas(&catalog_lifecycle, VC_CATALOG_STOPPED,
			VC_CATALOG_STARTING)) {
		return NULL;
	}

	memset(&runtime, 0, sizeof(runtime));
	atomic_clear(&runtime.stop_requested);
	atomic_clear(&catalog_active_operations);
	k_sem_reset(&catalog_quiesced);
	k_mutex_init(&runtime.lock);
	k_sem_init(&runtime.wake, 0, 1);
	k_msgq_init(&runtime.command_queue, runtime.command_buffer,
		     sizeof(struct vc_runtime_work_item),
		     CONFIG_VC_RUNTIME_COMMAND_QUEUE_DEPTH);

	ctrl = vc_controller_init(runtime_wake, &runtime);
	if (ctrl == NULL) {
		atomic_set(&catalog_lifecycle, VC_CATALOG_STOPPED);
		return NULL;
	}

	runtime.ctrl = ctrl;
	vc_runtime_auto_load(&runtime);

	tid = k_thread_create(&runtime.thread, vc_runtime_stack,
			      K_KERNEL_STACK_SIZEOF(vc_runtime_stack),
			      vc_runtime_worker, &runtime, NULL, NULL,
			      CONFIG_VC_RUNTIME_THREAD_PRIORITY, 0, K_FOREVER);
	if (tid == NULL) {
		atomic_set(&catalog_lifecycle, VC_CATALOG_STOPPED);
		return NULL;
	}
	catalog_runtime = &runtime;
	atomic_set(&catalog_lifecycle, VC_CATALOG_RUNNING);
	k_thread_start(&runtime.thread);

	return &runtime;
}

void vc_runtime_destroy(struct vc_runtime *runtime)
{
	if (runtime == NULL) {
		return;
	}

	if (!atomic_cas(&catalog_lifecycle, VC_CATALOG_RUNNING,
			VC_CATALOG_STOPPING)) {
		return;
	}
	if (atomic_get(&catalog_active_operations) != 0) {
		(void)k_sem_take(&catalog_quiesced, K_FOREVER);
	}
	catalog_runtime = NULL;
	atomic_set(&runtime->stop_requested, 1);
	k_sem_give(&runtime->wake);
	(void)k_thread_join(&runtime->thread, K_FOREVER);
	atomic_set(&catalog_lifecycle, VC_CATALOG_STOPPED);
}

enum vc_status vc_runtime_submit_command(struct vc_runtime *runtime,
					 const struct vc_runtime_command *cmd,
					 k_timeout_t timeout)
{
	struct vc_runtime_work_item work;
	struct k_sem result_sem;
	enum vc_status result = VC_ERR_UNSAFE_STATE;

	if (runtime == NULL || cmd == NULL) {
		return VC_ERR_INVALID_VALUE;
	}

	work.command = *cmd;
	work.command.result = &result;
	work.command.result_sem = &result_sem;
	k_sem_init(&result_sem, 0, 1);

	if (k_msgq_put(&runtime->command_queue, &work, timeout) != 0) {
		return VC_ERR_UNSAFE_STATE;
	}
	k_sem_give(&runtime->wake);

	/* Once queued, the worker owns pointers into this stack frame. Waiting
	 * forever is required to keep them valid; timeout only bounds admission. */
	(void)k_sem_take(&result_sem, K_FOREVER);

	return result;
}

enum vc_status vc_runtime_set_operating_mode(struct vc_runtime *runtime,
					     enum vc_operating_mode mode,
					     k_timeout_t timeout)
{
	struct vc_runtime_command cmd = {
		.type = VC_RUNTIME_CMD_SET_OPERATING_MODE,
		.payload.operating_mode = mode,
	};

	return vc_runtime_submit_command(runtime, &cmd, timeout);
}

enum vc_status vc_runtime_set_system_field(struct vc_runtime *runtime,
					   enum vc_config_field field,
					   uint16_t value,
					   k_timeout_t timeout)
{
	struct vc_runtime_command cmd = {
		.type = VC_RUNTIME_CMD_SET_SYSTEM_FIELD,
		.payload.field_write = { .field = field, .value = value },
	};

	return vc_runtime_submit_command(runtime, &cmd, timeout);
}

enum vc_status vc_runtime_set_channel_field(struct vc_runtime *runtime,
					    uint8_t channel,
					    enum vc_config_field field,
					    uint32_t value,
					    k_timeout_t timeout)
{
	struct vc_runtime_command cmd = {
		.type = VC_RUNTIME_CMD_SET_CHANNEL_FIELD,
		.channel = channel,
		.payload.field_write = { .field = field, .value = value },
	};

	return vc_runtime_submit_command(runtime, &cmd, timeout);
}

enum vc_status vc_runtime_start_sampling(struct vc_runtime *runtime)
{
	if (runtime == NULL) {
		return VC_ERR_INVALID_VALUE;
	}

	return vc_controller_start_sampling(runtime->ctrl);
}

enum vc_status vc_runtime_set_channel_cal_field(struct vc_runtime *runtime,
						uint8_t channel,
						enum vc_cal_field field,
						uint32_t value,
						k_timeout_t timeout)
{
	struct vc_runtime_command cmd = {
		.type = VC_RUNTIME_CMD_SET_CHANNEL_CAL_FIELD,
		.channel = channel,
		.payload.cal_field_write = { .field = field, .value = value },
	};

	return vc_runtime_submit_command(runtime, &cmd, timeout);
}

void vc_runtime_emergency_shutdown(void)
{
	struct vc_runtime *rt = catalog_runtime;

	vc_controller_emergency_shutdown(
		rt != NULL ? rt->ctrl : &vc_controller_canonical_state);
}
