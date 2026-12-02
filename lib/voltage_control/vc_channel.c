/*
 * Copyright (c) 2026 Jianwei
 * SPDX-License-Identifier: Apache-2.0
 */

#include "voltage_control/vc_channel.h"
#include "reg_store/reg_map.h"
#include <string.h>


static const struct smf_state vc_channel_states[VC_CHANNEL_SMF_COUNT] = {
	[VC_CHANNEL_SMF_DISABLED_SAFE]      = SMF_CREATE_STATE(NULL, NULL, NULL, NULL, NULL),
	[VC_CHANNEL_SMF_DISABLED_HV_ON]     = SMF_CREATE_STATE(NULL, NULL, NULL, NULL, NULL),
	[VC_CHANNEL_SMF_ENABLED_HOLDING]    = SMF_CREATE_STATE(NULL, NULL, NULL, NULL, NULL),
	[VC_CHANNEL_SMF_RAMPING]            = SMF_CREATE_STATE(NULL, NULL, NULL, NULL, NULL),
	[VC_CHANNEL_SMF_FAULT_LATCHED]      = SMF_CREATE_STATE(NULL, NULL, NULL, NULL, NULL),
	[VC_CHANNEL_SMF_RETRY_COOLDOWN]     = SMF_CREATE_STATE(NULL, NULL, NULL, NULL, NULL),
	[VC_CHANNEL_SMF_CALIBRATION_OUTPUT] = SMF_CREATE_STATE(NULL, NULL, NULL, NULL, NULL),
};

struct vc_channel_config vc_channel_default_config(void)
{
	return (struct vc_channel_config){
		.configured_output_enabled = IS_ENABLED(CONFIG_VC_DEFAULT_OUTPUT_ENABLED),
		.ramp_up_step = CONFIG_VC_DEFAULT_RAMP_STEP,
		.ramp_up_interval = 1,
		.ramp_down_step = CONFIG_VC_DEFAULT_RAMP_STEP,
		.ramp_down_interval = 1,
		.current_limit_threshold = CONFIG_VC_DEFAULT_CURRENT_LIMIT,
		.recovery_policy_mode = VC_RECOVERY_MANUAL_LATCH,
		.current_safe_band_pct = CONFIG_VC_DEFAULT_CURRENT_SAFE_BAND_PCT,
		.current_protection_output_action = VC_OUTPUT_ACTION_DISABLE_IMMEDIATE,
	};
}

static struct vc_channel_cal_config default_cal_config(void)
{
	return (struct vc_channel_cal_config){
		.output_calib_k = CONFIG_VC_DEFAULT_OUTPUT_CAL_K,
		.output_calib_k_exp = CONFIG_VC_DEFAULT_OUTPUT_CAL_K_EXP,
		.measured_voltage_calib_k = CONFIG_VC_DEFAULT_MEASURED_V_CAL_K,
		.measured_voltage_calib_k_exp = CONFIG_VC_DEFAULT_MEASURED_V_CAL_K_EXP,
		.measured_current_calib_k = CONFIG_VC_DEFAULT_MEASURED_I_CAL_K,
		.measured_current_calib_k_exp = CONFIG_VC_DEFAULT_MEASURED_I_CAL_K_EXP,
	};
}

/* Calibration gain is mantissa x 10^exp (decimal floating-point), not a fixed
 * divisor - this is what lets the same field represent both jw_hvb's
 * sub-unity attenuated-ADC gains and a future variant's super-unity gains
 * (e.g. jw_lvb's ~5.6x/~16x) without widening the wire register. exp is
 * range-checked to [-9, 4] at the write site (vc_channel_set_cal_field) -
 * that range is what keeps this multiply/divide inside int64_t even at
 * worst-case type extremes; see docs/guide/channel-capability-model.md
 * calibration section for the derivation. */
static const int64_t vc_pow10_table[] = {
	1, 10, 100, 1000, 10000, 100000, 1000000, 10000000, 100000000, 1000000000,
};

static int64_t apply_gain(int64_t raw, uint16_t mantissa, int16_t exp)
{
	int64_t scaled = raw * (int64_t)mantissa;

	if (exp > 0) {
		scaled *= vc_pow10_table[exp];
	} else if (exp < 0) {
		scaled /= vc_pow10_table[-exp];
	}
	return scaled;
}

static void set_smf_state(struct vc_channel *ch, enum vc_channel_smf_state state)
{
	smf_set_state(SMF_CTX(ch), &vc_channel_states[state]);
}

static bool channel_has_cap(const struct vc_channel *ch, uint16_t cap)
{
	return (ch->capabilities & cap) == cap;
}

static bool has_hard_safety_fault(const struct vc_channel *ch)
{
	return (ch->active_fault_cause & (VC_FAULT_HARDWARE | VC_FAULT_INTERLOCK)) != 0;
}

static int16_t clamp_int16(int64_t value)
{
	if (value > INT16_MAX) {
		return INT16_MAX;
	}
	if (value < INT16_MIN) {
		return INT16_MIN;
	}
	return (int16_t)value;
}

static uint16_t raw_drive_from_target(const struct vc_channel *ch, int32_t target)
{
	int64_t raw = apply_gain(target, ch->cal_config.output_calib_k,
				  ch->cal_config.output_calib_k_exp) +
		      ch->cal_config.output_calib_b;

	if (raw <= 0) {
		return 0;
	}
	if (raw > UINT16_MAX) {
		return UINT16_MAX;
	}
	return (uint16_t)raw;
}

static void apply_hw(struct vc_channel *ch)
{
	if (ch->dev == NULL) {
		return;
	}
	const struct vc_channel_api *api = ch->dev->api;

	if (api == NULL) {
		return;
	}

	bool enable;
	uint16_t code;

	if (ch->cal_output_enabled) {
		enable = true;
		code = ch->raw_dac_readback;
	} else if (ch->output_enabled) {
		enable = true;
		code = raw_drive_from_target(ch, ch->operational_target_voltage);
	} else if (vc_channel_get_smf_state(ch) == VC_CHANNEL_SMF_DISABLED_HV_ON) {
		enable = true;
		code = 0;
	} else {
		enable = false;
		code = 0;
	}

	if (api->set_output) {
		api->set_output(ch->dev, code);
	}
	if (api->set_enable) {
		api->set_enable(ch->dev, enable);
	}
}

static bool sensor_is_stale(bool has_sample, uint64_t last_sample_ms,
			    uint64_t now_ms)
{
	const uint64_t timeout_ms = CONFIG_VC_MEASUREMENT_STALE_TIMEOUT_MS;

	if (!has_sample) {
		return now_ms >= timeout_ms;
	}
	return (now_ms - last_sample_ms) > timeout_ms;
}

static bool is_measurement_stale(const struct vc_channel *ch)
{
	if (channel_has_cap(ch, CH_CAP_VOLTAGE_MEASUREMENT) &&
	    sensor_is_stale(ch->has_voltage_sample, ch->last_voltage_sample_ms,
			    ch->uptime_ms)) {
		return true;
	}
	if (channel_has_cap(ch, CH_CAP_CURRENT_MEASUREMENT) &&
	    sensor_is_stale(ch->has_current_sample, ch->last_current_sample_ms,
			    ch->uptime_ms)) {
		return true;
	}
	return false;
}

static void update_status_bits(struct vc_channel *ch)
{
	enum vc_channel_smf_state state = vc_channel_get_smf_state(ch);
	uint16_t bits = 0;

	if (state == VC_CHANNEL_SMF_ENABLED_HOLDING ||
	    state == VC_CHANNEL_SMF_RAMPING) {
		bits |= CH_STATUS_OUTPUT_DRIVE_NONZERO;
	} else if (ch->operational_target_voltage != 0 ||
		   ch->measured_voltage != 0) {
		bits |= CH_STATUS_OUTPUT_DRIVE_NONZERO;
	}
	if (ch->output_enabled) {
		bits |= CH_STATUS_OUTPUT_ENABLE_ACTIVE;
	}
	if (state == VC_CHANNEL_SMF_RAMPING) {
		bits |= CH_STATUS_RAMPING_ACTIVE;
	}
	if (state == VC_CHANNEL_SMF_FAULT_LATCHED ||
	    state == VC_CHANNEL_SMF_RETRY_COOLDOWN) {
		bits |= CH_STATUS_ACTIVE_FAULT;
	}
	if (ch->fault_history_cause != 0) {
		bits |= CH_STATUS_FAULT_HISTORY;
	}
	if (state == VC_CHANNEL_SMF_RETRY_COOLDOWN) {
		bits |= CH_STATUS_COOLDOWN_ACTIVE;
	}
	if (is_measurement_stale(ch)) {
		bits |= CH_STATUS_MEASUREMENT_STALE;
	}
	ch->status_bits = bits;
}

static bool is_valid_host_output_action(enum vc_output_action action)
{
	return action == VC_OUTPUT_ACTION_NONE ||
	       action == VC_OUTPUT_ACTION_ENABLE ||
	       action == VC_OUTPUT_ACTION_DISABLE_GRACEFUL ||
	       action == VC_OUTPUT_ACTION_DISABLE_IMMEDIATE ||
	       action == VC_OUTPUT_ACTION_DISABLE_FORCE;
}

static bool is_valid_channel_fault_command(enum vc_channel_fault_command cmd)
{
	return cmd >= VC_CHANNEL_FAULT_COMMAND_NONE &&
	       cmd <= VC_CHANNEL_FAULT_COMMAND_CLEAR_HISTORY;
}

static bool is_valid_protection_mode(enum vc_protection_mode mode)
{
	return mode <= VC_PROTECTION_MODE_APPLY_OUTPUT_ACTION;
}

static bool is_valid_protection_output_action(enum vc_output_action action)
{
	switch (action) {
	case VC_OUTPUT_ACTION_NONE:
	case VC_OUTPUT_ACTION_DISABLE_GRACEFUL:
	case VC_OUTPUT_ACTION_DISABLE_IMMEDIATE:
	case VC_OUTPUT_ACTION_DISABLE_FORCE:
		return true;
	default:
		return false;
	}
}

static enum vc_status validate_capability_config(
	const struct vc_channel *ch,
	const struct vc_channel_config *old_cfg,
	const struct vc_channel_config *new_cfg)
{
	if (!channel_has_cap(ch, CH_CAP_RAW_OUTPUT_DRIVE)) {
		if (new_cfg->configured_target_voltage != 0 ||
		    new_cfg->ramp_up_step != old_cfg->ramp_up_step ||
		    new_cfg->ramp_up_interval != old_cfg->ramp_up_interval ||
		    new_cfg->ramp_down_step != old_cfg->ramp_down_step ||
		    new_cfg->ramp_down_interval != old_cfg->ramp_down_interval) {
			return VC_ERR_UNSUPPORTED_CAPABILITY;
		}
	} else if (new_cfg->configured_output_enabled != old_cfg->configured_output_enabled) {
		/* DAC channels express AUTOMATIC-mode intent via target voltage only. */
		return VC_ERR_UNSUPPORTED_CAPABILITY;
	}
	if (!channel_has_cap(ch, CH_CAP_OUTPUT_ENABLE) &&
	    new_cfg->configured_output_enabled != old_cfg->configured_output_enabled) {
		/* Locked-always-on channels can't have their startup policy changed
		 * either, even though the live disable action is already refused. */
		return VC_ERR_UNSUPPORTED_CAPABILITY;
	}
	if (!channel_has_cap(ch, CH_CAP_CURRENT_MEASUREMENT)) {
		if (new_cfg->current_protection_mode != VC_PROTECTION_MODE_DISABLED ||
		    new_cfg->current_protection_output_action != old_cfg->current_protection_output_action ||
		    new_cfg->current_limit_threshold != old_cfg->current_limit_threshold) {
			return VC_ERR_UNSUPPORTED_CAPABILITY;
		}
	}
	if (!channel_has_cap(ch, CH_CAP_RAW_OUTPUT_DRIVE) ||
	    !channel_has_cap(ch, CH_CAP_VOLTAGE_MEASUREMENT)) {
		if (new_cfg->auto_derate_step != old_cfg->auto_derate_step) {
			return VC_ERR_UNSUPPORTED_CAPABILITY;
		}
	}
	return VC_OK;
}

static void apply_protection_action(struct vc_channel *ch,
				    enum vc_output_action action)
{
	ch->last_protection_output_action = action;

	if (!channel_has_cap(ch, CH_CAP_RAW_OUTPUT_DRIVE)) {
		action = VC_OUTPUT_ACTION_DISABLE_FORCE;
	}

	switch (action) {
	case VC_OUTPUT_ACTION_DISABLE_GRACEFUL:
		ch->graceful_ramp_dest = 0;
		ch->ramp_to_disable = true;
		ch->output_enabled = true;
		ch->ramping = true;
		set_smf_state(ch, VC_CHANNEL_SMF_RAMPING);
		break;
	case VC_OUTPUT_ACTION_DISABLE_IMMEDIATE:
		ch->output_enabled = false;
		ch->ramping = false;
		ch->ramp_to_disable = false;
		ch->operational_target_voltage = 0;
		set_smf_state(ch, VC_CHANNEL_SMF_DISABLED_HV_ON);
		break;
	case VC_OUTPUT_ACTION_DISABLE_FORCE:
		ch->output_enabled = false;
		ch->ramping = false;
		ch->ramp_to_disable = false;
		ch->operational_target_voltage = 0;
		set_smf_state(ch, VC_CHANNEL_SMF_DISABLED_SAFE);
		break;
	default:
		break;
	}
	apply_hw(ch);
}

static void tick_current_protection(struct vc_channel *ch)
{
	const struct vc_channel_config *cfg = &ch->config;

	if (ch->active_fault_cause != 0) {
		return;
	}
	if (ch->ramping) {
		return;
	}
	if (cfg->current_protection_mode == VC_PROTECTION_MODE_DISABLED) {
		return;
	}
	if (ch->measured_current <= cfg->current_limit_threshold) {
		return;
	}

	ch->fault_history_cause |= VC_FAULT_CURRENT;

	if (cfg->current_protection_mode != VC_PROTECTION_MODE_APPLY_OUTPUT_ACTION) {
		return;
	}

	ch->active_fault_cause |= VC_FAULT_CURRENT;
	ch->last_fault_timestamp = ch->uptime_ref;
	apply_protection_action(ch, cfg->current_protection_output_action);
	set_smf_state(ch, VC_CHANNEL_SMF_FAULT_LATCHED);
}

static void force_safe_state(struct vc_channel *ch)
{
	ch->output_enabled = false;
	ch->ramping = false;
	ch->recovering = false;
	ch->cooldown_remaining_ms = 0;
	ch->cal_output_enabled = 0;
	ch->raw_dac_readback = 0;
	ch->operational_target_voltage = 0;
	set_smf_state(ch, VC_CHANNEL_SMF_DISABLED_SAFE);
	apply_hw(ch);
}

static bool is_safe_to_clear_active(const struct vc_channel *ch)
{
	const struct vc_channel_config *cfg = &ch->config;
	int32_t safe_limit;

	if (ch->active_fault_cause & VC_FAULT_CURRENT) {
		safe_limit = (int32_t)cfg->current_limit_threshold *
			     (100 - (int32_t)cfg->current_safe_band_pct) / 100;
		if (ch->measured_current > safe_limit) {
			return false;
		}
	}
	return true;
}

static bool current_fault_only(const struct vc_channel *ch)
{
	return ch->active_fault_cause == VC_FAULT_CURRENT;
}

static uint16_t count_active_retries(const struct vc_channel *ch)
{
	uint32_t window_ms = (uint32_t)ch->config.auto_retry_window * 1000;
	uint16_t count = 0;

	for (uint8_t i = 0; i < ch->retry_timestamp_count; i++) {
		if (ch->uptime_ref - ch->retry_timestamps_ms[i] <= window_ms) {
			count++;
		}
	}
	return count;
}

static void record_retry_attempt(struct vc_channel *ch)
{
	if (ch->retry_timestamp_count < CONFIG_VC_MAX_RETRY_HISTORY) {
		ch->retry_timestamps_ms[ch->retry_timestamp_count++] = ch->uptime_ref;
		return;
	}
	memmove(&ch->retry_timestamps_ms[0], &ch->retry_timestamps_ms[1],
		sizeof(ch->retry_timestamps_ms[0]) * (CONFIG_VC_MAX_RETRY_HISTORY - 1));
	ch->retry_timestamps_ms[CONFIG_VC_MAX_RETRY_HISTORY - 1] = ch->uptime_ref;
}

static void tick_recovery(struct vc_channel *ch, const struct vc_system_config *sys_cfg,
			   uint32_t dt_ms)
{
	const struct vc_channel_config *cfg = &ch->config;

	if (sys_cfg->operating_mode != VC_OPERATING_MODE_AUTOMATIC) {
		return;
	}
	if (!current_fault_only(ch)) {
		return;
	}
	if (cfg->recovery_policy_mode != VC_RECOVERY_AUTO_RETRY &&
	    cfg->recovery_policy_mode != VC_RECOVERY_AUTO_DERATE_RETRY) {
		return;
	}
	if (ch->ramping) {
		return;
	}

	if (vc_channel_get_smf_state(ch) != VC_CHANNEL_SMF_RETRY_COOLDOWN) {
		ch->cooldown_remaining_ms = (uint32_t)cfg->auto_retry_delay * 1000;
		set_smf_state(ch, VC_CHANNEL_SMF_RETRY_COOLDOWN);
		update_status_bits(ch);
	}

	if (ch->cooldown_remaining_ms > dt_ms) {
		ch->cooldown_remaining_ms -= dt_ms;
		return;
	}
	ch->cooldown_remaining_ms = 0;

	if (!is_safe_to_clear_active(ch)) {
		return;
	}

	uint16_t retry_count = count_active_retries(ch);

	if (retry_count >= cfg->auto_retry_max_count) {
		ch->active_fault_cause |= VC_FAULT_RETRY_EXHAUST;
		set_smf_state(ch, VC_CHANNEL_SMF_FAULT_LATCHED);
		update_status_bits(ch);
		return;
	}

	int32_t target = cfg->configured_target_voltage;

	if (cfg->recovery_policy_mode == VC_RECOVERY_AUTO_DERATE_RETRY) {
		target -= (int32_t)(retry_count + 1) * cfg->auto_derate_step;
		if (target <= 0) {
			ch->active_fault_cause |= VC_FAULT_RETRY_EXHAUST;
			set_smf_state(ch, VC_CHANNEL_SMF_FAULT_LATCHED);
			update_status_bits(ch);
			return;
		}
	}

	record_retry_attempt(ch);
	ch->active_fault_cause = 0;
	ch->recovering = true;
	ch->recovery_target = (int16_t)target;
	ch->output_enabled = true;
	apply_hw(ch);
	update_status_bits(ch);
}

/* ---- Measurement callback — registered with hw driver ---- */

static void vc_channel_meas_ready(uint8_t channel, void *user_data)
{
	struct vc_channel *ch = user_data;

	ARG_UNUSED(channel);
	if (ch->wake_fn) {
		ch->wake_fn(ch->wake_user_data);
	}
}

/* ---- Public API ---- */

void vc_channel_init(struct vc_channel *ch,
		     const struct device *dev,
		     uint8_t index, uint16_t caps,
		     struct vc_channel_buffer *meas,
		     vc_wake_fn_t wake_fn, void *wake_user_data)
{
	memset(ch, 0, sizeof(*ch));
	ch->dev = dev;
	ch->index = index;
	ch->capabilities = caps;
	ch->meas = meas;
	ch->wake_fn = wake_fn;
	ch->wake_user_data = wake_user_data;
	ch->config = vc_channel_default_config();
	ch->cal_config = default_cal_config();
	smf_set_initial(SMF_CTX(ch), &vc_channel_states[VC_CHANNEL_SMF_DISABLED_SAFE]);

	if (dev != NULL && dev->api != NULL) {
		const struct vc_channel_api *api = dev->api;

		if (api->set_meas_callback) {
			api->set_meas_callback(dev, vc_channel_meas_ready, ch);
		}
		if (api->get_dt_defaults) {
			api->get_dt_defaults(dev, &ch->config, &ch->cal_config);
		}
	}
}

void vc_channel_run(struct vc_channel *ch, uint32_t dt_ms,
			    const struct vc_system_config *sys_cfg)
{
	ch->uptime_ms += dt_ms;
	ch->uptime_ref = (uint32_t)ch->uptime_ms;

	if (ch->meas != NULL) {
		int32_t raw_voltage, raw_current;
		uint32_t voltage_ts, current_ts;

		vc_channel_buffer_read(ch->meas, &raw_voltage, &voltage_ts,
				       &raw_current, &current_ts);
		if (voltage_ts != ch->last_consumed_voltage_ts) {
			vc_channel_consume_voltage(ch, raw_voltage);
			ch->last_consumed_voltage_ts = voltage_ts;
		}
		if (current_ts != ch->last_consumed_current_ts) {
			vc_channel_consume_current(ch, raw_current);
			ch->last_consumed_current_ts = current_ts;
		}
	}

	vc_channel_tick_ramp(ch, dt_ms, sys_cfg);
	tick_recovery(ch, sys_cfg, dt_ms);
	update_status_bits(ch);
}

void vc_channel_tick_freshness(struct vc_channel *ch, uint32_t dt_ms)
{
	ch->uptime_ms += dt_ms;
	ch->uptime_ref = (uint32_t)ch->uptime_ms;

	if (ch->meas != NULL) {
		int32_t raw_voltage, raw_current;
		uint32_t voltage_ts, current_ts;

		vc_channel_buffer_read(ch->meas, &raw_voltage, &voltage_ts,
				       &raw_current, &current_ts);
		if (voltage_ts != ch->last_consumed_voltage_ts) {
			ch->last_consumed_voltage_ts = voltage_ts;
			ch->has_voltage_sample = true;
			ch->last_voltage_sample_ms = ch->uptime_ms;
		}
		if (current_ts != ch->last_consumed_current_ts) {
			ch->last_consumed_current_ts = current_ts;
			ch->has_current_sample = true;
			ch->last_current_sample_ms = ch->uptime_ms;
		}
	}

	update_status_bits(ch);
}

enum vc_channel_smf_state vc_channel_get_smf_state(const struct vc_channel *ch)
{
	const struct smf_ctx *ctx = SMF_CTX((struct vc_channel *)ch);

	return (enum vc_channel_smf_state)(ctx->current - &vc_channel_states[0]);
}

enum vc_status vc_channel_get_config(const struct vc_channel *ch,
				     struct vc_channel_config *cfg)
{
	*cfg = ch->config;
	return VC_OK;
}

enum vc_status vc_channel_set_config(struct vc_channel *ch,
				     const struct vc_channel_config *cfg)
{
	enum vc_status st;

	st = validate_capability_config(ch, &ch->config, cfg);
	if (st != VC_OK) {
		return st;
	}
	if (cfg->configured_target_voltage > CONFIG_VC_MAX_TARGET_VOLTAGE ||
	    cfg->configured_target_voltage < 0) {
		return VC_ERR_INVALID_VALUE;
	}
	if (cfg->current_limit_threshold < 0) {
		return VC_ERR_INVALID_VALUE;
	}
	if (!is_valid_protection_mode(cfg->current_protection_mode) ||
	    !is_valid_protection_output_action(cfg->current_protection_output_action)) {
		return VC_ERR_INVALID_VALUE;
	}

	ch->config = *cfg;
	apply_hw(ch);
	update_status_bits(ch);
	return VC_OK;
}

enum vc_status vc_channel_set_field(struct vc_channel *ch,
				    enum vc_config_field field, uint16_t value)
{
	switch (field) {
	case VC_FIELD_CONFIGURED_TARGET_VOLTAGE:
		if (!channel_has_cap(ch, CH_CAP_RAW_OUTPUT_DRIVE)) {
			return VC_ERR_UNSUPPORTED_CAPABILITY;
		}
		if ((int16_t)value > CONFIG_VC_MAX_TARGET_VOLTAGE ||
		    (int16_t)value < 0) {
			return VC_ERR_INVALID_VALUE;
		}
		ch->config.configured_target_voltage = (int16_t)value;
		break;
	case VC_FIELD_CONFIGURED_OUTPUT_ENABLED:
		/* Fixed-voltage channels only (no target to gate the AUTOMATIC-mode
		 * invariant on instead); also refused when CH_CAP_OUTPUT_ENABLE is
		 * absent, so a locked-always-on channel's startup policy can't be
		 * flipped off via config even though the live disable action is
		 * already refused — see vc_channel_output_action(). */
		if (channel_has_cap(ch, CH_CAP_RAW_OUTPUT_DRIVE) ||
		    !channel_has_cap(ch, CH_CAP_OUTPUT_ENABLE)) {
			return VC_ERR_UNSUPPORTED_CAPABILITY;
		}
		ch->config.configured_output_enabled = (value != 0);
		break;
	case VC_FIELD_RAMP_UP_STEP:
		if (!channel_has_cap(ch, CH_CAP_RAW_OUTPUT_DRIVE)) {
			return VC_ERR_UNSUPPORTED_CAPABILITY;
		}
		ch->config.ramp_up_step = value;
		break;
	case VC_FIELD_RAMP_UP_INTERVAL:
		if (!channel_has_cap(ch, CH_CAP_RAW_OUTPUT_DRIVE)) {
			return VC_ERR_UNSUPPORTED_CAPABILITY;
		}
		ch->config.ramp_up_interval = value;
		break;
	case VC_FIELD_RAMP_DOWN_STEP:
		if (!channel_has_cap(ch, CH_CAP_RAW_OUTPUT_DRIVE)) {
			return VC_ERR_UNSUPPORTED_CAPABILITY;
		}
		ch->config.ramp_down_step = value;
		break;
	case VC_FIELD_RAMP_DOWN_INTERVAL:
		if (!channel_has_cap(ch, CH_CAP_RAW_OUTPUT_DRIVE)) {
			return VC_ERR_UNSUPPORTED_CAPABILITY;
		}
		ch->config.ramp_down_interval = value;
		break;
	case VC_FIELD_RECOVERY_POLICY_MODE:
		ch->config.recovery_policy_mode =
			(enum vc_recovery_policy_mode)value;
		break;
	case VC_FIELD_AUTO_RETRY_DELAY:
		ch->config.auto_retry_delay = value;
		break;
	case VC_FIELD_AUTO_RETRY_MAX_COUNT:
		if (value > CONFIG_VC_MAX_RETRY_HISTORY) {
			return VC_ERR_INVALID_VALUE;
		}
		ch->config.auto_retry_max_count = value;
		break;
	case VC_FIELD_AUTO_RETRY_WINDOW:
		ch->config.auto_retry_window = value;
		break;
	case VC_FIELD_CURRENT_SAFE_BAND_PCT:
		ch->config.current_safe_band_pct = value;
		break;
	case VC_FIELD_CURRENT_PROTECTION_MODE:
		if (!channel_has_cap(ch, CH_CAP_CURRENT_MEASUREMENT)) {
			return VC_ERR_UNSUPPORTED_CAPABILITY;
		}
		if (!is_valid_protection_mode((enum vc_protection_mode)value)) {
			return VC_ERR_INVALID_VALUE;
		}
		ch->config.current_protection_mode =
			(enum vc_protection_mode)value;
		break;
	case VC_FIELD_CURRENT_PROT_OUT_ACTION:
		if (!channel_has_cap(ch, CH_CAP_CURRENT_MEASUREMENT)) {
			return VC_ERR_UNSUPPORTED_CAPABILITY;
		}
		if (!is_valid_protection_output_action(
			    (enum vc_output_action)value)) {
			return VC_ERR_INVALID_VALUE;
		}
		ch->config.current_protection_output_action =
			(enum vc_output_action)value;
		break;
	case VC_FIELD_CURRENT_LIMIT_THRESHOLD:
		if (!channel_has_cap(ch, CH_CAP_CURRENT_MEASUREMENT)) {
			return VC_ERR_UNSUPPORTED_CAPABILITY;
		}
		if ((int16_t)value < 0) {
			return VC_ERR_INVALID_VALUE;
		}
		ch->config.current_limit_threshold = (int16_t)value;
		break;
	case VC_FIELD_AUTO_DERATE_STEP:
		if (!channel_has_cap(ch, CH_CAP_RAW_OUTPUT_DRIVE) ||
		    !channel_has_cap(ch, CH_CAP_VOLTAGE_MEASUREMENT)) {
			return VC_ERR_UNSUPPORTED_CAPABILITY;
		}
		ch->config.auto_derate_step = value;
		break;
	default:
		return VC_ERR_INVALID_VALUE;
	}

	apply_hw(ch);
	update_status_bits(ch);
	return VC_OK;
}

void vc_channel_get_snapshot(const struct vc_channel *ch,
			     struct vc_channel_snapshot *snap)
{
	memset(snap, 0, sizeof(*snap));
	snap->measured_voltage = ch->measured_voltage;
	snap->measured_current = ch->measured_current;
	snap->operational_target_voltage = ch->operational_target_voltage;
	snap->status_bits = ch->status_bits;
	snap->active_fault_cause = ch->active_fault_cause;
	snap->fault_history_cause = ch->fault_history_cause;
	snap->last_protection_output_action = ch->last_protection_output_action;
	snap->auto_retry_count = count_active_retries(ch);
	snap->auto_cooldown_remaining = (uint16_t)(ch->cooldown_remaining_ms / 1000);
	snap->last_fault_timestamp = ch->last_fault_timestamp;
	snap->channel_capability_flags = ch->capabilities;
	snap->raw_adc_voltage = ch->raw_adc_voltage;
	snap->raw_adc_current = ch->raw_adc_current;
	snap->raw_dac_readback = ch->raw_dac_readback;
	snap->cal_output_enabled = ch->cal_output_enabled;
}

enum vc_status vc_channel_output_action(struct vc_channel *ch,
					enum vc_output_action action)
{
	if (!is_valid_host_output_action(action)) {
		return VC_ERR_INVALID_COMMAND;
	}

	if (!channel_has_cap(ch, CH_CAP_RAW_OUTPUT_DRIVE)) {
		if (action == VC_OUTPUT_ACTION_DISABLE_GRACEFUL ||
		    action == VC_OUTPUT_ACTION_DISABLE_IMMEDIATE) {
			action = VC_OUTPUT_ACTION_DISABLE_FORCE;
		}
	}

	/* Locked-always-on channels (no CH_CAP_OUTPUT_ENABLE) refuse explicit
	 * disable commands. This only gates the user-facing command path here —
	 * internal fault/overcurrent-protection force-disable (apply_protection_action)
	 * is untouched, so hardware protection still works on these channels. */
	if (!channel_has_cap(ch, CH_CAP_OUTPUT_ENABLE) &&
	    (action == VC_OUTPUT_ACTION_DISABLE_GRACEFUL ||
	     action == VC_OUTPUT_ACTION_DISABLE_IMMEDIATE ||
	     action == VC_OUTPUT_ACTION_DISABLE_FORCE)) {
		return VC_ERR_UNSUPPORTED_CAPABILITY;
	}

	switch (action) {
	case VC_OUTPUT_ACTION_ENABLE:
		if (ch->active_fault_cause != 0) {
			return VC_ERR_UNSAFE_STATE;
		}
		ch->output_enabled = true;
		ch->ramping = true;
		ch->ramp_to_disable = false;
		set_smf_state(ch, VC_CHANNEL_SMF_RAMPING);
		break;
	case VC_OUTPUT_ACTION_DISABLE_GRACEFUL:
		ch->graceful_ramp_dest = 0;
		ch->ramp_to_disable = true;
		ch->output_enabled = true;
		ch->ramping = true;
		ch->cooldown_remaining_ms = 0;
		set_smf_state(ch, VC_CHANNEL_SMF_RAMPING);
		break;
	case VC_OUTPUT_ACTION_DISABLE_IMMEDIATE:
		ch->output_enabled = false;
		ch->ramping = false;
		ch->ramp_to_disable = false;
		ch->operational_target_voltage = 0;
		set_smf_state(ch, VC_CHANNEL_SMF_DISABLED_HV_ON);
		break;
	case VC_OUTPUT_ACTION_DISABLE_FORCE:
		ch->output_enabled = false;
		ch->ramping = false;
		ch->ramp_to_disable = false;
		ch->operational_target_voltage = 0;
		set_smf_state(ch, VC_CHANNEL_SMF_DISABLED_SAFE);
		break;
	default:
		return VC_OK;
	}
	apply_hw(ch);
	update_status_bits(ch);
	return VC_OK;
}

enum vc_status vc_channel_fault_command(struct vc_channel *ch,
					enum vc_channel_fault_command cmd)
{
	if (!is_valid_channel_fault_command(cmd)) {
		return VC_ERR_INVALID_COMMAND;
	}

	switch (cmd) {
	case VC_CHANNEL_FAULT_COMMAND_CLEAR_ACTIVE:
		if (ch->active_fault_cause == 0) {
			break;
		}
		if (!is_safe_to_clear_active(ch)) {
			return VC_ERR_UNSAFE_STATE;
		}
		ch->active_fault_cause = 0;
		set_smf_state(ch, VC_CHANNEL_SMF_DISABLED_SAFE);
		break;
	case VC_CHANNEL_FAULT_COMMAND_CLEAR_HISTORY:
		ch->fault_history_cause = 0;
		break;
	default:
		break;
	}
	update_status_bits(ch);
	return VC_OK;
}

void vc_channel_consume_voltage(struct vc_channel *ch, int32_t raw_voltage)
{
	ch->raw_adc_voltage = raw_voltage;
	ch->measured_voltage = clamp_int16(
		apply_gain(raw_voltage, ch->cal_config.measured_voltage_calib_k,
			   ch->cal_config.measured_voltage_calib_k_exp) +
		ch->cal_config.measured_voltage_calib_b);
	ch->has_voltage_sample = true;
	ch->last_voltage_sample_ms = ch->uptime_ms;

	update_status_bits(ch);
}

void vc_channel_consume_current(struct vc_channel *ch, int32_t raw_current)
{
	ch->raw_adc_current = raw_current;
	ch->measured_current = clamp_int16(
		apply_gain(raw_current, ch->cal_config.measured_current_calib_k,
			   ch->cal_config.measured_current_calib_k_exp) +
		ch->cal_config.measured_current_calib_b);
	ch->has_current_sample = true;
	ch->last_current_sample_ms = ch->uptime_ms;

	if (!ch->ramping) {
		tick_current_protection(ch);
	}
	update_status_bits(ch);
}

void vc_channel_consume_fault(struct vc_channel *ch, uint16_t fault_cause)
{
	ch->active_fault_cause |= fault_cause;
	ch->fault_history_cause |= fault_cause;
	force_safe_state(ch);
	update_status_bits(ch);
}

void vc_channel_tick_ramp(struct vc_channel *ch, uint32_t dt_ms,
			  const struct vc_system_config *sys_cfg)
{
	const struct vc_channel_config *cfg = &ch->config;
	int16_t target, current;
	uint16_t step, interval;
	uint32_t interval_ms;

	ARG_UNUSED(sys_cfg);

	if (!ch->output_enabled) {
		return;
	}
	if (ch->active_fault_cause != 0 && !ch->ramp_to_disable) {
		return;
	}

	target = ch->ramp_to_disable ? ch->graceful_ramp_dest
	       : ch->recovering ? ch->recovery_target
	       : cfg->configured_target_voltage;
	current = ch->operational_target_voltage;

	if (current == target) {
		if (ch->ramping) {
			ch->ramping = false;
			if (ch->ramp_to_disable) {
				ch->ramp_to_disable = false;
				ch->output_enabled = false;
				set_smf_state(ch, VC_CHANNEL_SMF_DISABLED_SAFE);
				apply_hw(ch);
				update_status_bits(ch);
			} else {
				ch->recovering = false;
				set_smf_state(ch, VC_CHANNEL_SMF_ENABLED_HOLDING);
			}
		}
		return;
	}

	ch->ramping = true;

	if (current < target) {
		step = cfg->ramp_up_step;
		interval = cfg->ramp_up_interval;
	} else {
		step = cfg->ramp_down_step;
		interval = cfg->ramp_down_interval;
	}

	if (step == 0 || interval == 0) {
		ch->operational_target_voltage = target;
		ch->ramping = false;
		if (ch->ramp_to_disable) {
			ch->ramp_to_disable = false;
			ch->output_enabled = false;
			set_smf_state(ch, VC_CHANNEL_SMF_DISABLED_SAFE);
		} else {
			ch->recovering = false;
			set_smf_state(ch, VC_CHANNEL_SMF_ENABLED_HOLDING);
		}
		apply_hw(ch);
		update_status_bits(ch);
		return;
	}

	interval_ms = (uint32_t)interval * 1000;
	ch->ramp_accum_ms += dt_ms;

	while (ch->ramp_accum_ms >= interval_ms && current != target) {
		ch->ramp_accum_ms -= interval_ms;
		if (current < target) {
			current += (int16_t)step;
			if (current > target) {
				current = target;
			}
		} else {
			current -= (int16_t)step;
			if (current < target) {
				current = target;
			}
		}
	}

	ch->operational_target_voltage = current;
	if (current == target) {
		ch->ramping = false;
		if (ch->ramp_to_disable) {
			ch->ramp_to_disable = false;
			ch->output_enabled = false;
			set_smf_state(ch, VC_CHANNEL_SMF_DISABLED_SAFE);
		} else {
			ch->recovering = false;
			set_smf_state(ch, VC_CHANNEL_SMF_ENABLED_HOLDING);
		}
	}
	apply_hw(ch);
	update_status_bits(ch);
}

/* ---- Calibration session ---- */

void vc_channel_reset_calibration(struct vc_channel *ch, bool entering)
{
	ch->output_enabled = false;
	ch->ramping = false;
	ch->ramp_accum_ms = 0;
	ch->cooldown_remaining_ms = 0;
	ch->operational_target_voltage = 0;
	ch->measured_voltage = 0;
	ch->measured_current = 0;
	ch->raw_dac_readback = 0;
	ch->cal_output_enabled = 0;
	ch->raw_adc_voltage = 0;
	ch->raw_adc_current = 0;

	if (entering) {
		set_smf_state(ch, VC_CHANNEL_SMF_CALIBRATION_OUTPUT);
	} else {
		set_smf_state(ch, VC_CHANNEL_SMF_DISABLED_SAFE);
	}
	apply_hw(ch);
	update_status_bits(ch);
}

enum vc_status vc_channel_cal_set_output_enable(struct vc_channel *ch,
						bool enable)
{
	if (!channel_has_cap(ch, CH_CAP_RAW_OUTPUT_DRIVE)) {
		return VC_ERR_UNSUPPORTED_CAPABILITY;
	}

	if (enable) {
		if (has_hard_safety_fault(ch)) {
			return VC_ERR_UNSAFE_STATE;
		}
		ch->cal_output_enabled = 1;
	} else {
		ch->cal_output_enabled = 0;
		ch->raw_dac_readback = 0;
		ch->raw_adc_voltage = 0;
		ch->raw_adc_current = 0;
	}
	apply_hw(ch);
	return VC_OK;
}

enum vc_status vc_channel_cal_set_raw_dac(struct vc_channel *ch, uint32_t code)
{
	if (!channel_has_cap(ch, CH_CAP_RAW_OUTPUT_DRIVE)) {
		return VC_ERR_UNSUPPORTED_CAPABILITY;
	}
	if (code > CONFIG_VC_CAL_MAX_RAW_DAC) {
		return VC_ERR_INVALID_VALUE;
	}
	if (code != 0 && has_hard_safety_fault(ch)) {
		return VC_ERR_UNSAFE_STATE;
	}
	if (code != 0 && !ch->cal_output_enabled) {
		return VC_ERR_UNSAFE_STATE;
	}
	ch->raw_dac_readback = (uint16_t)code;
	apply_hw(ch);
	return VC_OK;
}

enum vc_status vc_channel_cal_sample(struct vc_channel *ch)
{
	int32_t raw_voltage = 0, raw_current = 0;
	uint32_t voltage_ts, current_ts;
	bool has_voltage = channel_has_cap(ch, CH_CAP_VOLTAGE_MEASUREMENT);
	bool has_current = channel_has_cap(ch, CH_CAP_CURRENT_MEASUREMENT);

	if (!has_voltage && !has_current) {
		return VC_ERR_UNSUPPORTED_CAPABILITY;
	}
	if (ch->meas != NULL) {
		vc_channel_buffer_read(ch->meas, &raw_voltage, &voltage_ts,
				       &raw_current, &current_ts);
	}
	/* Only the measurement kinds this channel actually has are meaningful;
	 * the buffer's other field is never published by the driver and would
	 * otherwise read as a bogus zero reading instead of "not applicable". */
	if (has_voltage) {
		ch->raw_adc_voltage = raw_voltage;
	}
	if (has_current) {
		ch->raw_adc_current = raw_current;
	}
	return VC_OK;
}

enum vc_status vc_channel_cal_commit(struct vc_channel *ch)
{
	if (ch->cal_output_enabled || ch->raw_dac_readback != 0 ||
	    has_hard_safety_fault(ch)) {
		return VC_ERR_UNSAFE_STATE;
	}
	return VC_OK;
}

/* ---- Calibration config API ---- */

enum vc_status vc_channel_get_cal_config(const struct vc_channel *ch,
					  struct vc_channel_cal_config *cal)
{
	*cal = ch->cal_config;
	return VC_OK;
}

/* Bounds the apply_gain() multiply/divide to stay inside int64_t even at
 * worst-case raw/mantissa type extremes - see the comment on vc_pow10_table
 * above. Every identified real-world need (jw_hvb, jw_lvb, a hypothetical
 * 3.3V-2000V output variant) fits with several decades of margin inside this
 * range. */
#define VC_CAL_K_EXP_MIN (-9)
#define VC_CAL_K_EXP_MAX (4)

static bool cal_k_exp_in_range(int16_t exp)
{
	return exp >= VC_CAL_K_EXP_MIN && exp <= VC_CAL_K_EXP_MAX;
}

enum vc_status vc_channel_set_cal_field(struct vc_channel *ch,
					 enum vc_cal_field field, uint16_t value)
{
	switch (field) {
	case VC_CAL_FIELD_OUTPUT_K:
		ch->cal_config.output_calib_k = value;
		break;
	case VC_CAL_FIELD_OUTPUT_B:
		ch->cal_config.output_calib_b = (int16_t)value;
		break;
	case VC_CAL_FIELD_OUTPUT_K_EXP:
		if (!cal_k_exp_in_range((int16_t)value)) {
			return VC_ERR_INVALID_VALUE;
		}
		ch->cal_config.output_calib_k_exp = (int16_t)value;
		break;
	case VC_CAL_FIELD_MEASURED_V_K:
		ch->cal_config.measured_voltage_calib_k = value;
		break;
	case VC_CAL_FIELD_MEASURED_V_B:
		ch->cal_config.measured_voltage_calib_b = (int16_t)value;
		break;
	case VC_CAL_FIELD_MEASURED_V_K_EXP:
		if (!cal_k_exp_in_range((int16_t)value)) {
			return VC_ERR_INVALID_VALUE;
		}
		ch->cal_config.measured_voltage_calib_k_exp = (int16_t)value;
		break;
	case VC_CAL_FIELD_MEASURED_I_K:
		ch->cal_config.measured_current_calib_k = value;
		break;
	case VC_CAL_FIELD_MEASURED_I_B:
		ch->cal_config.measured_current_calib_b = (int16_t)value;
		break;
	case VC_CAL_FIELD_MEASURED_I_K_EXP:
		if (!cal_k_exp_in_range((int16_t)value)) {
			return VC_ERR_INVALID_VALUE;
		}
		ch->cal_config.measured_current_calib_k_exp = (int16_t)value;
		break;
	default:
		return VC_ERR_INVALID_VALUE;
	}
	apply_hw(ch);
	return VC_OK;
}

void vc_channel_load_cal(struct vc_channel *ch,
			  const struct vc_channel_cal_config *cal)
{
	ch->cal_config = *cal;
	apply_hw(ch);
}
