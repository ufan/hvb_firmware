/*
 * Copyright (c) 2026 Jianwei
 * SPDX-License-Identifier: Apache-2.0
 *
 * Protocol-neutral register identity types — zero Zephyr or firmware
 * dependencies, usable directly from C99 firmware and C++17 host tools alike.
 */

#ifndef REG_STORE_REG_IDS_H
#define REG_STORE_REG_IDS_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef uint32_t reg_id_t;

#define REG_GLOBAL_INSTANCE 0xffU

#define REG_ID(module, instance, field) \
	((((reg_id_t)(module) & 0xffU) << 24) | \
	 (((reg_id_t)(instance) & 0xffU) << 16) | \
	 ((reg_id_t)(field) & 0xffffU))
#define REG_ID_GLOBAL(module, field) \
	REG_ID((module), REG_GLOBAL_INSTANCE, (field))
#define REG_ID_MODULE(id)   (((id) >> 24) & 0xffU)
#define REG_ID_INSTANCE(id) (((id) >> 16) & 0xffU)
#define REG_ID_FIELD(id)    ((id) & 0xffffU)

enum reg_type {
	REG_U16,
	REG_S16,
	REG_U32,
	REG_S32,
	REG_BOOL,
	REG_ENUM,
};

enum reg_access {
	REG_RO,
	REG_RW,
	REG_WO,
};

enum reg_category {
	REG_MEASUREMENT_RAW,
	REG_MEASUREMENT_DERIVED,
	REG_RUNTIME_STATE,
	REG_FIXED,
	REG_CONFIG,
	REG_COMMAND,
};

enum reg_status {
	REG_OK = 0,
	REG_NOT_FOUND = -1,
	REG_INVALID_ARGUMENT = -2,
	REG_INVALID_VALUE = -3,
	REG_READ_ONLY = -4,
	REG_WRITE_ONLY = -5,
	REG_UNSUPPORTED = -6,
	REG_BUSY = -7,
	REG_IO_ERROR = -8,
};

union reg_value {
	uint16_t u16;
	int16_t s16;
	uint32_t u32;
	int32_t s32;
	bool boolean;
};

struct reg_descriptor;
typedef const struct reg_descriptor *reg_handle_t;

#ifdef __cplusplus
}
#endif

#endif /* REG_STORE_REG_IDS_H */
