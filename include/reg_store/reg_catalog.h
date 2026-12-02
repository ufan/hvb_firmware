/*
 * Copyright (c) 2026 Jianwei
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef REG_STORE_REG_CATALOG_H
#define REG_STORE_REG_CATALOG_H

#include "reg_store/reg_ids.h"

#include <zephyr/kernel.h>
#include <zephyr/sys/iterable_sections.h>

#ifdef __cplusplus
extern "C" {
#endif

struct reg_owner {
	enum reg_status (*read)(const struct reg_descriptor *desc,
				union reg_value *value);
	enum reg_status (*write)(const struct reg_descriptor *desc,
				 union reg_value value,
				 k_timeout_t timeout);
};

struct reg_descriptor {
	reg_id_t id;
	enum reg_type type;
	enum reg_access access;
	enum reg_category category;
	void *value;
	const struct reg_owner *owner;
};

/*
 * Two-digit lowercase hex tokens for compile-time module and instance indices.
 * Zephyr's ITERABLE_SECTION_ROM emits KEEP(*(SORT_BY_NAME(._reg_descriptor.static.*))),
 * so fixed-width lowercase hex section keys r_<MM>_<II>_<0xFFFF> guarantee
 * strictly ascending reg_id_t order in ROM (e.g. ch10 -> 0a sorts after ch2 -> 02)
 * with zero RAM shadow tables and zero boot-time sorting overhead.
 */
#define Z_REG_HEX2_0                          00
#define Z_REG_HEX2_1                          01
#define Z_REG_HEX2_2                          02
#define Z_REG_HEX2_3                          03
#define Z_REG_HEX2_4                          04
#define Z_REG_HEX2_5                          05
#define Z_REG_HEX2_6                          06
#define Z_REG_HEX2_7                          07
#define Z_REG_HEX2_8                          08
#define Z_REG_HEX2_9                          09
#define Z_REG_HEX2_10                         0a
#define Z_REG_HEX2_11                         0b
#define Z_REG_HEX2_12                         0c
#define Z_REG_HEX2_13                         0d
#define Z_REG_HEX2_14                         0e
#define Z_REG_HEX2_15                         0f
#define Z_REG_HEX2_0x00                       00
#define Z_REG_HEX2_0x01                       01
#define Z_REG_HEX2_0x02                       02
#define Z_REG_HEX2_0x03                       03
#define Z_REG_HEX2_0x04                       04
#define Z_REG_HEX2_0xfe                       fe
#define Z_REG_HEX2_0xff                       ff
#define Z_REG_HEX2_255                        ff
#define Z_REG_HEX2_REG_MODULE_SYSTEM_STATUS   01
#define Z_REG_HEX2_REG_MODULE_VOLTAGE_CONTROL 02
#define Z_REG_HEX2_REG_MODULE_MODBUS_ADAPTER  03
#define Z_REG_HEX2_REG_MODULE_ENV_MONITOR     04
#define Z_REG_HEX2_REG_GLOBAL_INSTANCE        ff

#define Z_REG_HEX2(x) _CONCAT(Z_REG_HEX2_, x)
#define Z_REG_SORT_KEY_PASTE(m, i, f) r_##m##_##i##_##f
#define Z_REG_SORT_KEY_EXPAND(m, i, f) Z_REG_SORT_KEY_PASTE(m, i, f)
#define REG_SORT_KEY(mod_tok, inst_tok, field_hex4) \
	Z_REG_SORT_KEY_EXPAND(Z_REG_HEX2(mod_tok), Z_REG_HEX2(inst_tok), field_hex4)

#define REG_DESCRIPTOR_DEFINE_SORTED(name, sort_key, reg_id, reg_type_, \
				     reg_access_, reg_category_, value_ptr_, \
				     owner_ptr_) \
	const STRUCT_SECTION_ITERABLE_NAMED(reg_descriptor, sort_key, name) = { \
		.id = (reg_id), \
		.type = (reg_type_), \
		.access = (reg_access_), \
		.category = (reg_category_), \
		.value = (void *)(value_ptr_), \
		.owner = (owner_ptr_), \
	}

#define REG_DESCRIPTOR_DEFINE_ID(name, mod_tok, inst_tok, field_hex4, \
				 reg_type_, reg_access_, reg_category_, \
				 value_ptr_, owner_ptr_) \
	REG_DESCRIPTOR_DEFINE_SORTED( \
		name, REG_SORT_KEY(mod_tok, inst_tok, field_hex4), \
		REG_ID((mod_tok), (inst_tok), (field_hex4)), \
		reg_type_, reg_access_, reg_category_, value_ptr_, owner_ptr_)

#define REG_DESCRIPTOR_DEFINE(name, reg_id, reg_type_, reg_access_, \
			      reg_category_, value_ptr_, owner_ptr_) \
	REG_DESCRIPTOR_DEFINE_SORTED(name, name, reg_id, reg_type_, \
				     reg_access_, reg_category_, value_ptr_, \
				     owner_ptr_)

const struct reg_descriptor *reg_describe(reg_id_t id);
enum reg_status reg_read_descriptor(const struct reg_descriptor *desc,
				    union reg_value *out);
enum reg_status reg_read_bound_value(const struct reg_descriptor *desc,
				     union reg_value *out);
enum reg_status reg_write_descriptor(const struct reg_descriptor *desc,
				     union reg_value value,
				     k_timeout_t timeout);
enum reg_status reg_read(reg_id_t id, union reg_value *out);
enum reg_status reg_write(reg_id_t id, union reg_value value,
			  k_timeout_t timeout);

static inline enum reg_status reg_handle_read(reg_handle_t handle,
					       union reg_value *out)
{
	return reg_read_descriptor(handle, out);
}

static inline enum reg_status reg_handle_write(reg_handle_t handle,
						union reg_value value,
						k_timeout_t timeout)
{
	return reg_write_descriptor(handle, value, timeout);
}

#ifdef __cplusplus
}
#endif

#endif /* REG_STORE_REG_CATALOG_H */
