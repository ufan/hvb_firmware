/*
 * Copyright (c) 2026 Jianwei
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef REG_STORE_REG_SCHEMA_H
#define REG_STORE_REG_SCHEMA_H

#include "dt-bindings/voltage_control/capabilities.h"
#include "reg_store/reg_ids.h"

#ifdef __cplusplus
extern "C" {
#endif

enum reg_module_id {
	REG_MODULE_INVALID = 0,
	REG_MODULE_SYSTEM_STATUS = 1,
	REG_MODULE_VOLTAGE_CONTROL = 2,
	REG_MODULE_MODBUS_ADAPTER = 3,
	REG_MODULE_ENV_MONITOR = 4,
};

enum reg_vc_field {
#define VC_REG16(name, field, type, access, category, cap_gate) \
	REG_VC_FIELD_##name = field,
#define VC_REG32(name, field, type, access, category, cap_gate) \
	REG_VC_FIELD_##name = field,
#include "reg_store/vc_regs.def"
#undef VC_REG16
#undef VC_REG32
};

enum reg_vc_ordinal {
#define VC_REG16(name, field, type, access, category, cap_gate) \
	REG_VC_ORD_##name,
#define VC_REG32 VC_REG16
#include "reg_store/vc_regs.def"
#undef VC_REG16
#undef VC_REG32
	REG_VC_ORD_COUNT,
};

enum reg_vc_global_field {
#define VC_GLOBAL_REG(name, field, type, access, category) \
	REG_VC_GLOBAL_FIELD_##name = field,
#include "reg_store/vc_global_regs.def"
#undef VC_GLOBAL_REG
};

enum reg_vc_global_ordinal {
#define VC_GLOBAL_REG(name, field, type, access, category) \
	REG_VC_GLOBAL_ORD_##name,
#include "reg_store/vc_global_regs.def"
#undef VC_GLOBAL_REG
	REG_VC_GLOBAL_ORD_COUNT,
};

enum reg_sys_status_field {
#define SYS_STATUS_REG(name, field, type, access, category) \
	REG_SYS_STATUS_FIELD_##name = field,
#include "reg_store/sys_status_regs.def"
#undef SYS_STATUS_REG
};

enum reg_modbus_field {
#define MODBUS_REG(name, field, type, access, category) \
	REG_MODBUS_FIELD_##name = field,
#include "reg_store/modbus_regs.def"
#undef MODBUS_REG
};

enum reg_env_monitor_field {
#define ENV_MONITOR_REG(name, field, type, access, category) \
	REG_ENV_MONITOR_FIELD_##name = field,
#include "reg_store/env_monitor_regs.def"
#undef ENV_MONITOR_REG
};

#define REG_VC_ID(channel, field) \
	REG_ID(REG_MODULE_VOLTAGE_CONTROL, (channel), (field))
#define REG_VC_GLOBAL_ID(field) \
	REG_ID_GLOBAL(REG_MODULE_VOLTAGE_CONTROL, (field))
#define REG_SYS_STATUS_ID(field) \
	REG_ID(REG_MODULE_SYSTEM_STATUS, 0, (field))
#define REG_MODBUS_ID(field) \
	REG_ID(REG_MODULE_MODBUS_ADAPTER, 0, (field))
#define REG_ENV_MONITOR_ID(field) \
	REG_ID(REG_MODULE_ENV_MONITOR, 0, (field))

#define REG_MODBUS_PROTOCOL_MAJOR_ID \
	REG_MODBUS_ID(REG_MODBUS_FIELD_PROTOCOL_MAJOR)
#define REG_SYS_STATUS_UPTIME_ID \
	REG_SYS_STATUS_ID(REG_SYS_STATUS_FIELD_UPTIME)
#define REG_VC_GLOBAL_SUPPORTED_CHANNELS_ID \
	REG_VC_GLOBAL_ID(REG_VC_GLOBAL_FIELD_SUPPORTED_CHANNELS)

#define REG_VC_STATUS_BITS_ID(channel) \
	REG_VC_ID((channel), REG_VC_FIELD_STATUS_BITS)

static inline bool reg_vc_cap_eval(uint16_t caps, uint16_t req_all,
				   uint16_t req_any, uint16_t forbid)
{
	return ((caps & req_all) == req_all) &&
	       (req_any == 0U || (caps & req_any) != 0U) &&
	       ((caps & forbid) == 0U);
}

static inline bool reg_vc_field_supported(uint16_t field, uint16_t caps)
{
#define VC_CAP_NONE \
	reg_vc_cap_eval(caps, 0U, 0U, 0U)
#define VC_CAP_ALL(mask) \
	reg_vc_cap_eval(caps, (uint16_t)(mask), 0U, 0U)
#define VC_CAP_ANY(mask) \
	reg_vc_cap_eval(caps, 0U, (uint16_t)(mask), 0U)
#define VC_CAP_ALL_WITHOUT(req, excl) \
	reg_vc_cap_eval(caps, (uint16_t)(req), 0U, (uint16_t)(excl))

	switch (field) {
#define VC_REG16(name, sem_field, type, access, category, cap_gate) \
	case (sem_field): \
		return (cap_gate);
#define VC_REG32 VC_REG16
#include "reg_store/vc_regs.def"
#undef VC_REG16
#undef VC_REG32
	default:
		return true;
	}

#undef VC_CAP_NONE
#undef VC_CAP_ALL
#undef VC_CAP_ANY
#undef VC_CAP_ALL_WITHOUT
}

static inline bool reg_vc_ordinal_supported(enum reg_vc_ordinal ordinal,
					    uint16_t caps)
{
#define VC_CAP_NONE \
	reg_vc_cap_eval(caps, 0U, 0U, 0U)
#define VC_CAP_ALL(mask) \
	reg_vc_cap_eval(caps, (uint16_t)(mask), 0U, 0U)
#define VC_CAP_ANY(mask) \
	reg_vc_cap_eval(caps, 0U, (uint16_t)(mask), 0U)
#define VC_CAP_ALL_WITHOUT(req, excl) \
	reg_vc_cap_eval(caps, (uint16_t)(req), 0U, (uint16_t)(excl))

	switch (ordinal) {
#define VC_REG16(name, sem_field, type, access, category, cap_gate) \
	case REG_VC_ORD_##name: \
		return (cap_gate);
#define VC_REG32 VC_REG16
#include "reg_store/vc_regs.def"
#undef VC_REG16
#undef VC_REG32
	default:
		return false;
	}

#undef VC_CAP_NONE
#undef VC_CAP_ALL
#undef VC_CAP_ANY
#undef VC_CAP_ALL_WITHOUT
}

reg_handle_t reg_vc_channel_handle(uint8_t channel,
				   enum reg_vc_ordinal ordinal);
reg_handle_t reg_vc_global_handle(enum reg_vc_global_ordinal ordinal);

#ifdef __cplusplus
}
#endif

#endif /* REG_STORE_REG_SCHEMA_H */
