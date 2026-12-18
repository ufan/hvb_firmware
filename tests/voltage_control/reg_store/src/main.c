/*
 * Copyright (c) 2026 Jianwei
 * SPDX-License-Identifier: Apache-2.0
 */

#include <zephyr/ztest.h>

#include "reg_store/reg_catalog.h"
#include "reg_store/reg_map.h"
#include "reg_store/reg_schema.h"

#ifdef CONFIG_VC_RUNTIME
#include "modbus_adapter/modbus_adapter.h"
#include "voltage_control/vc.h"
#endif

static uint16_t mutable_value = 7U;
static const uint16_t fixed_value = 42U;

static enum reg_status test_write(const struct reg_descriptor *desc,
				  union reg_value value,
				  k_timeout_t timeout)
{
	ARG_UNUSED(timeout);
	if (value.u16 > 100U) {
		return REG_INVALID_VALUE;
	}
	*(uint16_t *)desc->value = value.u16;
	return REG_OK;
}

static const struct reg_owner test_owner = {
	.write = test_write,
};

REG_DESCRIPTOR_DEFINE_ID(test_fixed_reg,
	0xfe, 0, 0x0001, REG_U16, REG_RO, REG_FIXED,
	&fixed_value, NULL);
REG_DESCRIPTOR_DEFINE_ID(test_mutable_reg,
	0xfe, 0, 0x0002, REG_U16, REG_RW, REG_CONFIG,
	&mutable_value, &test_owner);
REG_DESCRIPTOR_DEFINE_ID(test_command_reg,
	0xfe, 0, 0x0003, REG_U16, REG_WO, REG_COMMAND,
	NULL, &test_owner);

ZTEST_SUITE(reg_store, NULL, NULL, NULL, NULL, NULL);

ZTEST(reg_store, test_structured_register_id)
{
	reg_id_t id = REG_ID(0x12, 0x34, 0x5678);

	zassert_equal(REG_ID_MODULE(id), 0x12);
	zassert_equal(REG_ID_INSTANCE(id), 0x34);
	zassert_equal(REG_ID_FIELD(id), 0x5678);
}

ZTEST(reg_store, test_semantic_ids_are_protocol_neutral_and_stable)
{
	zassert_not_equal(REG_MODULE_SYSTEM_STATUS,
			  REG_MODULE_MODBUS_ADAPTER);
	zassert_not_equal(REG_MODULE_SYSTEM_STATUS,
			  REG_MODULE_VOLTAGE_CONTROL);
	zassert_equal(REG_MODULE_ENV_MONITOR, 4U);
	zassert_equal(REG_ID_MODULE(REG_ENV_MONITOR_ID(
		REG_ENV_MONITOR_FIELD_EXT_ENV_TEMPERATURE)),
		      REG_MODULE_ENV_MONITOR);
	zassert_equal(REG_ID_MODULE(REG_MODBUS_PROTOCOL_MAJOR_ID),
		      REG_MODULE_MODBUS_ADAPTER);
	zassert_equal(REG_ID_MODULE(REG_SYS_STATUS_UPTIME_ID),
		      REG_MODULE_SYSTEM_STATUS);
	zassert_equal(REG_ID_INSTANCE(REG_VC_GLOBAL_SUPPORTED_CHANNELS_ID),
		      REG_GLOBAL_INSTANCE);
	zassert_equal(REG_ID_MODULE(REG_VC_STATUS_BITS_ID(15)),
		      REG_MODULE_VOLTAGE_CONTROL);
	zassert_equal(REG_ID_INSTANCE(REG_VC_STATUS_BITS_ID(15)), 15U);
	zassert_equal(REG_ID_FIELD(REG_VC_STATUS_BITS_ID(15)),
		      REG_VC_FIELD_STATUS_BITS);
}

ZTEST(reg_store, test_descriptor_handle_avoids_id_lookup_at_access_time)
{
	reg_handle_t handle = reg_describe(REG_ID(0xfe, 0, 2));
	union reg_value value = {};

	zassert_not_null(handle);
	zassert_equal(reg_handle_read(handle, &value), REG_OK);
	zassert_equal(value.u16, mutable_value);
	value.u16 = 23U;
	zassert_equal(reg_handle_write(handle, value, K_NO_WAIT), REG_OK);
	zassert_equal(mutable_value, 23U);
}

ZTEST(reg_store, test_catalog_ids_are_unique)
{
	STRUCT_SECTION_FOREACH(reg_descriptor, lhs) {
		STRUCT_SECTION_FOREACH(reg_descriptor, rhs) {
			if (lhs != rhs) {
				zassert_not_equal(lhs->id, rhs->id,
					  "duplicate register id 0x%08x", lhs->id);
			}
		}
	}
}

ZTEST(reg_store, test_catalog_section_is_strictly_sorted_and_bsearch_exact)
{
	size_t count = 0U;
	const struct reg_descriptor *first = NULL;
	const struct reg_descriptor *last = NULL;

	STRUCT_SECTION_COUNT(reg_descriptor, &count);
	zassert_true(count > 0U, "reg_descriptor section must not be empty");

	STRUCT_SECTION_GET(reg_descriptor, 0U, &first);
	STRUCT_SECTION_GET(reg_descriptor, count - 1U, &last);

	/* Boundary misses: 0, UINT32_MAX, before first, after last */
	zassert_is_null(reg_describe(0U));
	zassert_is_null(reg_describe(UINT32_MAX));
	if (first->id > 0U) {
		zassert_is_null(reg_describe(first->id - 1U));
	}
	if (last->id < UINT32_MAX) {
		zassert_is_null(reg_describe(last->id + 1U));
	}

	for (size_t i = 0U; i < count; i++) {
		const struct reg_descriptor *curr = NULL;

		STRUCT_SECTION_GET(reg_descriptor, i, &curr);
		zassert_equal(reg_describe(curr->id), curr,
			      "bsearch miss at index %zu (id 0x%08x)", i, curr->id);

		if (i > 0U) {
			const struct reg_descriptor *prev = NULL;

			STRUCT_SECTION_GET(reg_descriptor, i - 1U, &prev);
			zassert_true(prev->id < curr->id,
				     "non-monotonic descriptor order at %zu: 0x%08x >= 0x%08x",
				     i, prev->id, curr->id);

			/* Probe +/-1 interior gaps between adjacent descriptors */
			if (prev->id + 1U < curr->id) {
				zassert_is_null(reg_describe(prev->id + 1U));
				zassert_is_null(reg_describe(curr->id - 1U));
			}
		}
	}
}

ZTEST(reg_store, test_vc_capability_gates_agree_between_field_and_ordinal)
{
	const uint16_t cap_cases[] = {
		0U,
		CH_CAP_OUTPUT_ENABLE,
		CH_CAP_RAW_OUTPUT_DRIVE,
		CH_CAP_VOLTAGE_MEASUREMENT,
		CH_CAP_CURRENT_MEASUREMENT,
		CH_CAP_OUTPUT_ENABLE | CH_CAP_VOLTAGE_MEASUREMENT |
			CH_CAP_CURRENT_MEASUREMENT,
		CH_CAP_VOLTAGE_MEASUREMENT | CH_CAP_CURRENT_MEASUREMENT,
		CH_CAP_OUTPUT_ENABLE | CH_CAP_RAW_OUTPUT_DRIVE |
			CH_CAP_VOLTAGE_MEASUREMENT | CH_CAP_CURRENT_MEASUREMENT,
	};

	for (size_t i = 0U; i < ARRAY_SIZE(cap_cases); i++) {
		uint16_t caps = cap_cases[i];

#define VC_REG16(name, field, type, access, category, cap_gate) \
		zassert_equal(reg_vc_field_supported((field), caps), \
			      reg_vc_ordinal_supported(REG_VC_ORD_##name, caps), \
			      "field/ordinal gate mismatch for " #name);
#define VC_REG32 VC_REG16
#include "reg_store/vc_regs.def"
#undef VC_REG16
#undef VC_REG32

		/* Mutually exclusive CFG_TARGET_VOLTAGE vs CFG_OUTPUT_ENABLED */
		zassert_false(
			reg_vc_field_supported(REG_VC_FIELD_CFG_TARGET_VOLTAGE, caps) &&
			reg_vc_field_supported(REG_VC_FIELD_CFG_OUTPUT_ENABLED, caps));
	}
}

ZTEST(reg_store, test_modbus_v4_view_keeps_fixed_wire_layout)
{
	zassert_equal(VC_PROTOCOL_MAJOR, 4U);
	zassert_equal(VC_PROTOCOL_MINOR, 0U);
	zassert_equal(SYS_PROTOCOL_MAJOR, 0U);
	zassert_equal(SYS_OPERATING_MODE, 0U);
	zassert_equal(SYS_EXT_ENV_TEMPERATURE, 17U);
	zassert_equal(SYS_EXT_ENV_HUMIDITY, 18U);
	zassert_equal(SYS_EXT_ENV_PRESSURE, 19U);
	zassert_equal(SYS_EXT_ENV_STATUS, 20U);
	zassert_equal(SYS_VOLTAGE_UNIT_EXP, 21U);
	zassert_equal(SYS_EXT_ENV_POLL_INTERVAL, 4U);
	zassert_equal(CH_BLOCK_BASE(15), 1000U);
	zassert_equal(CH_MEASURED_VOLTAGE_HI, 12U);
	zassert_equal(CH_CFG_TARGET_VOLTAGE_HI, 4U);
	zassert_equal(EXT_BLOCK_BASE, 1064U);
}

ZTEST(reg_store, test_sys_input_wire_offsets_are_unique)
{
	uint8_t used[40] = {0};

	zassert_equal(used[SYS_PROTOCOL_MAJOR]++,        0, "offset %u reused", SYS_PROTOCOL_MAJOR);
	zassert_equal(used[SYS_PROTOCOL_MINOR]++,        0, "offset %u reused", SYS_PROTOCOL_MINOR);
	zassert_equal(used[SYS_VARIANT_ID]++,            0, "offset %u reused", SYS_VARIANT_ID);
	zassert_equal(used[SYS_CAPABILITY_FLAGS]++,      0, "offset %u reused", SYS_CAPABILITY_FLAGS);
	zassert_equal(used[SYS_SUPPORTED_CHANNELS]++,    0, "offset %u reused", SYS_SUPPORTED_CHANNELS);
	zassert_equal(used[SYS_ACTIVE_CHANNEL_MASK]++,   0, "offset %u reused", SYS_ACTIVE_CHANNEL_MASK);
	zassert_equal(used[SYS_BOARD_TEMPERATURE]++,     0, "offset %u reused", SYS_BOARD_TEMPERATURE);
	zassert_equal(used[SYS_BOARD_HUMIDITY]++,        0, "offset %u reused", SYS_BOARD_HUMIDITY);
	zassert_equal(used[SYS_UPTIME_HI]++,             0, "offset %u reused", SYS_UPTIME_HI);
	zassert_equal(used[SYS_UPTIME_LO]++,             0, "offset %u reused", SYS_UPTIME_LO);
	zassert_equal(used[SYS_FW_VERSION_HI]++,         0, "offset %u reused", SYS_FW_VERSION_HI);
	zassert_equal(used[SYS_FW_VERSION_LO]++,         0, "offset %u reused", SYS_FW_VERSION_LO);
	zassert_equal(used[SYS_ACTIVE_OPERATING_MODE]++, 0, "offset %u reused", SYS_ACTIVE_OPERATING_MODE);
	zassert_equal(used[SYS_STATUS]++,                0, "offset %u reused", SYS_STATUS);
	zassert_equal(used[SYS_FAULT_CAUSE]++,           0, "offset %u reused", SYS_FAULT_CAUSE);
	zassert_equal(used[SYS_CURRENT_UNIT_EXP]++,      0, "offset %u reused", SYS_CURRENT_UNIT_EXP);
	zassert_equal(used[SYS_BOARD_HW_REVISION]++,     0, "offset %u reused", SYS_BOARD_HW_REVISION);
	zassert_equal(used[SYS_EXT_ENV_TEMPERATURE]++,   0, "offset %u reused", SYS_EXT_ENV_TEMPERATURE);
	zassert_equal(used[SYS_EXT_ENV_HUMIDITY]++,      0, "offset %u reused", SYS_EXT_ENV_HUMIDITY);
	zassert_equal(used[SYS_EXT_ENV_PRESSURE]++,      0, "offset %u reused", SYS_EXT_ENV_PRESSURE);
	zassert_equal(used[SYS_EXT_ENV_STATUS]++,        0, "offset %u reused", SYS_EXT_ENV_STATUS);
	zassert_equal(used[SYS_VOLTAGE_UNIT_EXP]++,      0, "offset %u reused", SYS_VOLTAGE_UNIT_EXP);
}

ZTEST(reg_store, test_sys_holding_wire_offsets_are_unique)
{
	uint8_t used[40] = {0};

	zassert_equal(used[SYS_OPERATING_MODE]++,         0, "offset %u reused", SYS_OPERATING_MODE);
	zassert_equal(used[SYS_STARTUP_CHANNEL_POLICY]++, 0, "offset %u reused", SYS_STARTUP_CHANNEL_POLICY);
	zassert_equal(used[SYS_SLAVE_ADDRESS]++,          0, "offset %u reused", SYS_SLAVE_ADDRESS);
	zassert_equal(used[SYS_BAUD_RATE_CODE]++,         0, "offset %u reused", SYS_BAUD_RATE_CODE);
	zassert_equal(used[SYS_EXT_ENV_POLL_INTERVAL]++,  0, "offset %u reused", SYS_EXT_ENV_POLL_INTERVAL);
	zassert_equal(used[SYS_PARAM_ACTION]++,           0, "offset %u reused", SYS_PARAM_ACTION);
}

ZTEST(reg_store, test_channel_input_wire_offsets_are_unique)
{
	uint8_t used[CH_BLOCK_SIZE] = {0};

	zassert_equal(used[CH_STATUS_BITS]++,              0, "offset %u reused", CH_STATUS_BITS);
	zassert_equal(used[CH_ACTIVE_FAULT_CAUSE]++,       0, "offset %u reused", CH_ACTIVE_FAULT_CAUSE);
	zassert_equal(used[CH_FAULT_HISTORY_CAUSE]++,      0, "offset %u reused", CH_FAULT_HISTORY_CAUSE);
	zassert_equal(used[CH_LAST_PROT_OUT_ACTION]++,     0, "offset %u reused", CH_LAST_PROT_OUT_ACTION);
	zassert_equal(used[CH_AUTO_RETRY_COUNT]++,         0, "offset %u reused", CH_AUTO_RETRY_COUNT);
	zassert_equal(used[CH_AUTO_COOLDOWN_REMAINING]++,  0, "offset %u reused", CH_AUTO_COOLDOWN_REMAINING);
	zassert_equal(used[CH_LAST_FAULT_TIMESTAMP_HI]++,  0, "offset %u reused", CH_LAST_FAULT_TIMESTAMP_HI);
	zassert_equal(used[CH_LAST_FAULT_TIMESTAMP_LO]++,  0, "offset %u reused", CH_LAST_FAULT_TIMESTAMP_LO);
	zassert_equal(used[CH_OPER_TARGET_VOLTAGE_HI]++,   0, "offset %u reused", CH_OPER_TARGET_VOLTAGE_HI);
	zassert_equal(used[CH_OPER_TARGET_VOLTAGE_LO]++,   0, "offset %u reused", CH_OPER_TARGET_VOLTAGE_LO);
	zassert_equal(used[CH_CAPABILITY_FLAGS]++,         0, "offset %u reused", CH_CAPABILITY_FLAGS);
	zassert_equal(used[CH_MEASURED_VOLTAGE_HI]++,      0, "offset %u reused", CH_MEASURED_VOLTAGE_HI);
	zassert_equal(used[CH_MEASURED_VOLTAGE_LO]++,      0, "offset %u reused", CH_MEASURED_VOLTAGE_LO);
	zassert_equal(used[CH_RAW_ADC_VOLTAGE_HI]++,       0, "offset %u reused", CH_RAW_ADC_VOLTAGE_HI);
	zassert_equal(used[CH_RAW_ADC_VOLTAGE_LO]++,       0, "offset %u reused", CH_RAW_ADC_VOLTAGE_LO);
	zassert_equal(used[CH_MEASURED_CURRENT_HI]++,      0, "offset %u reused", CH_MEASURED_CURRENT_HI);
	zassert_equal(used[CH_MEASURED_CURRENT_LO]++,      0, "offset %u reused", CH_MEASURED_CURRENT_LO);
	zassert_equal(used[CH_RAW_ADC_CURRENT_HI]++,       0, "offset %u reused", CH_RAW_ADC_CURRENT_HI);
	zassert_equal(used[CH_RAW_ADC_CURRENT_LO]++,       0, "offset %u reused", CH_RAW_ADC_CURRENT_LO);
}

ZTEST(reg_store, test_channel_holding_wire_offsets_are_unique)
{
	uint8_t used[CH_BLOCK_SIZE] = {0};

	zassert_equal(used[CH_OUTPUT_ACTION]++,            0, "offset %u reused", CH_OUTPUT_ACTION);
	zassert_equal(used[CH_FAULT_CMD]++,                0, "offset %u reused", CH_FAULT_CMD);
	zassert_equal(used[CH_PARAM_ACTION]++,             0, "offset %u reused", CH_PARAM_ACTION);
	zassert_equal(used[CH_CFG_OUTPUT_ENABLED]++,       0, "offset %u reused", CH_CFG_OUTPUT_ENABLED);
	zassert_equal(used[CH_CFG_TARGET_VOLTAGE_HI]++,    0, "offset %u reused", CH_CFG_TARGET_VOLTAGE_HI);
	zassert_equal(used[CH_CFG_TARGET_VOLTAGE_LO]++,    0, "offset %u reused", CH_CFG_TARGET_VOLTAGE_LO);
	zassert_equal(used[CH_RAMP_UP_STEP_HI]++,          0, "offset %u reused", CH_RAMP_UP_STEP_HI);
	zassert_equal(used[CH_RAMP_UP_STEP_LO]++,          0, "offset %u reused", CH_RAMP_UP_STEP_LO);
	zassert_equal(used[CH_RAMP_UP_INTERVAL]++,         0, "offset %u reused", CH_RAMP_UP_INTERVAL);
	zassert_equal(used[CH_RAMP_DOWN_INTERVAL]++,       0, "offset %u reused", CH_RAMP_DOWN_INTERVAL);
	zassert_equal(used[CH_RAMP_DOWN_STEP_HI]++,        0, "offset %u reused", CH_RAMP_DOWN_STEP_HI);
	zassert_equal(used[CH_RAMP_DOWN_STEP_LO]++,        0, "offset %u reused", CH_RAMP_DOWN_STEP_LO);
	zassert_equal(used[CH_RECOVERY_POLICY_MODE]++,     0, "offset %u reused", CH_RECOVERY_POLICY_MODE);
	zassert_equal(used[CH_AUTO_RETRY_DELAY]++,         0, "offset %u reused", CH_AUTO_RETRY_DELAY);
	zassert_equal(used[CH_AUTO_RETRY_MAX_COUNT]++,     0, "offset %u reused", CH_AUTO_RETRY_MAX_COUNT);
	zassert_equal(used[CH_AUTO_RETRY_WINDOW]++,        0, "offset %u reused", CH_AUTO_RETRY_WINDOW);
	zassert_equal(used[CH_CURRENT_SAFE_BAND_PCT]++,    0, "offset %u reused", CH_CURRENT_SAFE_BAND_PCT);
	zassert_equal(used[CH_CURRENT_PROTECTION_MODE]++,  0, "offset %u reused", CH_CURRENT_PROTECTION_MODE);
	zassert_equal(used[CH_CURRENT_PROT_OUT_ACTION]++,  0, "offset %u reused", CH_CURRENT_PROT_OUT_ACTION);
	zassert_equal(used[CH_CURRENT_LIMIT_THRESHOLD_HI]++, 0, "offset %u reused", CH_CURRENT_LIMIT_THRESHOLD_HI);
	zassert_equal(used[CH_CURRENT_LIMIT_THRESHOLD_LO]++, 0, "offset %u reused", CH_CURRENT_LIMIT_THRESHOLD_LO);
	zassert_equal(used[CH_AUTO_DERATE_STEP_HI]++,      0, "offset %u reused", CH_AUTO_DERATE_STEP_HI);
	zassert_equal(used[CH_AUTO_DERATE_STEP_LO]++,      0, "offset %u reused", CH_AUTO_DERATE_STEP_LO);
	zassert_equal(used[CH_OUTPUT_CAL_K_HI]++,          0, "offset %u reused", CH_OUTPUT_CAL_K_HI);
	zassert_equal(used[CH_OUTPUT_CAL_K_LO]++,          0, "offset %u reused", CH_OUTPUT_CAL_K_LO);
	zassert_equal(used[CH_OUTPUT_CAL_B_HI]++,          0, "offset %u reused", CH_OUTPUT_CAL_B_HI);
	zassert_equal(used[CH_OUTPUT_CAL_B_LO]++,          0, "offset %u reused", CH_OUTPUT_CAL_B_LO);
	zassert_equal(used[CH_OUTPUT_CAL_K_EXP]++,         0, "offset %u reused", CH_OUTPUT_CAL_K_EXP);
	zassert_equal(used[CH_MEASURED_V_CAL_K_HI]++,      0, "offset %u reused", CH_MEASURED_V_CAL_K_HI);
	zassert_equal(used[CH_MEASURED_V_CAL_K_LO]++,      0, "offset %u reused", CH_MEASURED_V_CAL_K_LO);
	zassert_equal(used[CH_MEASURED_V_CAL_B_HI]++,      0, "offset %u reused", CH_MEASURED_V_CAL_B_HI);
	zassert_equal(used[CH_MEASURED_V_CAL_B_LO]++,      0, "offset %u reused", CH_MEASURED_V_CAL_B_LO);
	zassert_equal(used[CH_MEASURED_V_CAL_K_EXP]++,     0, "offset %u reused", CH_MEASURED_V_CAL_K_EXP);
	zassert_equal(used[CH_MEASURED_I_CAL_K_HI]++,      0, "offset %u reused", CH_MEASURED_I_CAL_K_HI);
	zassert_equal(used[CH_MEASURED_I_CAL_K_LO]++,      0, "offset %u reused", CH_MEASURED_I_CAL_K_LO);
	zassert_equal(used[CH_MEASURED_I_CAL_B_HI]++,      0, "offset %u reused", CH_MEASURED_I_CAL_B_HI);
	zassert_equal(used[CH_MEASURED_I_CAL_B_LO]++,      0, "offset %u reused", CH_MEASURED_I_CAL_B_LO);
	zassert_equal(used[CH_MEASURED_I_CAL_K_EXP]++,     0, "offset %u reused", CH_MEASURED_I_CAL_K_EXP);
	zassert_equal(used[CH_CAL_OUTPUT_ENABLE]++,        0, "offset %u reused", CH_CAL_OUTPUT_ENABLE);
	zassert_equal(used[CH_CAL_DAC_CODE]++,             0, "offset %u reused", CH_CAL_DAC_CODE);
	zassert_equal(used[CH_CAL_SAMPLE_CMD]++,           0, "offset %u reused", CH_CAL_SAMPLE_CMD);
	zassert_equal(used[CH_CAL_COMMIT_CMD]++,           0, "offset %u reused", CH_CAL_COMMIT_CMD);
}

ZTEST(reg_store, test_catalog_reads_fixed_and_mutable_values)
{
	union reg_value value = {};

	zassert_equal(reg_read(REG_ID(0xfe, 0, 1), &value), REG_OK);
	zassert_equal(value.u16, 42U);
	zassert_equal(reg_read(REG_ID(0xfe, 0, 2), &value), REG_OK);
	zassert_equal(value.u16, 7U);
}

ZTEST(reg_store, test_catalog_enforces_access_and_missing_ids)
{
	union reg_value value = { .u16 = 9U };

	zassert_equal(reg_write(REG_ID(0xfe, 0, 1), value, K_NO_WAIT),
		      REG_READ_ONLY);
	zassert_equal(reg_read(REG_ID(0xfe, 0, 3), &value), REG_WRITE_ONLY);
	zassert_equal(reg_read(REG_ID(9, 9, 9), &value), REG_NOT_FOUND);
}

ZTEST(reg_store, test_owner_write_commits_only_valid_values)
{
	union reg_value value = { .u16 = 99U };

	zassert_equal(reg_write(REG_ID(0xfe, 0, 2), value, K_MSEC(1)), REG_OK);
	zassert_equal(mutable_value, 99U);
	value.u16 = 101U;
	zassert_equal(reg_write(REG_ID(0xfe, 0, 2), value, K_MSEC(1)),
		      REG_INVALID_VALUE);
	zassert_equal(mutable_value, 99U);
}

#ifdef CONFIG_VC_RUNTIME
K_THREAD_STACK_DEFINE(post_destroy_writer_stack, 1024);
static struct k_thread post_destroy_writer_thread;
static struct k_sem post_destroy_writer_done;
static enum reg_status post_destroy_writer_status;

static void post_destroy_writer(void *p1, void *p2, void *p3)
{
	union reg_value value = { .u16 = 1U };

	ARG_UNUSED(p1);
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);
	post_destroy_writer_status = reg_write(REG_VC_GLOBAL_ID(
		REG_VC_GLOBAL_FIELD_STARTUP_CHANNEL_POLICY), value, K_NO_WAIT);
	k_sem_give(&post_destroy_writer_done);
}

ZTEST(reg_store, test_vc_catalog_is_unavailable_after_destroy)
{
	struct vc_ctx *ctx = vc_init();
	union reg_value value = {};
	int completed;

	zassert_not_null(ctx);
	vc_destroy(ctx);
	zassert_equal(reg_read(REG_VC_GLOBAL_SUPPORTED_CHANNELS_ID, &value),
		      REG_BUSY);

	k_sem_init(&post_destroy_writer_done, 0, 1);
	(void)k_thread_create(&post_destroy_writer_thread,
		post_destroy_writer_stack,
		K_THREAD_STACK_SIZEOF(post_destroy_writer_stack),
		post_destroy_writer, NULL, NULL, NULL,
		K_PRIO_PREEMPT(0), 0, K_NO_WAIT);
	completed = k_sem_take(&post_destroy_writer_done, K_MSEC(100));
	if (completed != 0) {
		k_thread_abort(&post_destroy_writer_thread);
	}
	zassert_equal(completed, 0, "catalog write blocked after destroy");
	zassert_equal(post_destroy_writer_status, REG_BUSY);
}

ZTEST(reg_store, test_vc_singleton_rejects_second_create)
{
	struct vc_ctx *first = vc_init();
	struct vc_ctx *second;

	zassert_not_null(first);
	second = vc_init();
	zassert_is_null(second);
	vc_destroy(first);
}

ZTEST(reg_store, test_fixed_vc_globals_are_directly_bound)
{
	const enum reg_vc_global_ordinal fixed_ordinals[] = {
		REG_VC_GLOBAL_ORD_VARIANT_ID,
		REG_VC_GLOBAL_ORD_CAPABILITY_FLAGS,
		REG_VC_GLOBAL_ORD_SUPPORTED_CHANNELS,
		REG_VC_GLOBAL_ORD_ACTIVE_CHANNEL_MASK,
	};

	for (size_t i = 0; i < ARRAY_SIZE(fixed_ordinals); i++) {
		reg_handle_t handle = reg_vc_global_handle(fixed_ordinals[i]);

		zassert_not_null(handle);
		zassert_not_null(handle->value, "fixed ordinal %u is callback-only",
				 fixed_ordinals[i]);
	}
}

ZTEST(reg_store, test_sixteen_channel_catalog_is_statically_composed)
{
	struct vc_ctx *ctx = vc_init();
	struct vc_mb_adapter *mb;
	reg_handle_t handle;
	union reg_value value = {};
	uint16_t word;

	zassert_not_null(ctx);
	mb = vc_mb_adapter_create();
	zassert_not_null(mb);
	handle = reg_vc_channel_handle(15, REG_VC_ORD_CFG_TARGET_VOLTAGE);
	zassert_not_null(handle);
	zassert_equal(handle->id,
		REG_VC_ID(15, REG_VC_FIELD_CFG_TARGET_VOLTAGE));
	zassert_not_null(reg_describe(
		REG_VC_ID(15, REG_VC_FIELD_STATUS_BITS)));
	zassert_true((uintptr_t)reg_describe(REG_VC_STATUS_BITS_ID(2)) <
		     (uintptr_t)reg_describe(REG_VC_STATUS_BITS_ID(9)));
	zassert_true((uintptr_t)reg_describe(REG_VC_STATUS_BITS_ID(9)) <
		     (uintptr_t)reg_describe(REG_VC_STATUS_BITS_ID(10)));
	zassert_true((uintptr_t)reg_describe(REG_VC_STATUS_BITS_ID(10)) <
		     (uintptr_t)reg_describe(REG_VC_STATUS_BITS_ID(15)));
	zassert_true((uintptr_t)reg_describe(REG_VC_STATUS_BITS_ID(15)) <
		     (uintptr_t)reg_describe(REG_VC_GLOBAL_SUPPORTED_CHANNELS_ID));
	zassert_equal(reg_read(REG_VC_GLOBAL_ID(
			       REG_VC_GLOBAL_FIELD_SUPPORTED_CHANNELS),
			       &value), REG_OK);
	zassert_equal(value.u16, 16U);
	uint16_t hi, lo;

	zassert_equal(vc_mb_input_rd(mb,
		CH_BLOCK_BASE(15) + CH_CAPABILITY_FLAGS, &word), VC_MB_OK);
	zassert_not_equal(word, 0U);
	zassert_equal(vc_mb_holding_wr(mb,
		CH_BLOCK_BASE(15) + CH_CFG_TARGET_VOLTAGE_HI, 0x0001U), VC_MB_OK);
	zassert_equal(vc_mb_holding_wr(mb,
		CH_BLOCK_BASE(15) + CH_CFG_TARGET_VOLTAGE_LO, 0x86A0U), VC_MB_OK);
	zassert_equal(vc_mb_holding_rd(mb,
		CH_BLOCK_BASE(15) + CH_CFG_TARGET_VOLTAGE_HI, &hi), VC_MB_OK);
	zassert_equal(vc_mb_holding_rd(mb,
		CH_BLOCK_BASE(15) + CH_CFG_TARGET_VOLTAGE_LO, &lo), VC_MB_OK);
	zassert_equal(((uint32_t)hi << 16) | lo, 100000U);
	vc_destroy(ctx);
}
#endif
