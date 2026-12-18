/*
 * Copyright (c) 2026 Jianwei
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/settings/settings.h>

#include "voltage_control/vc_storage.h"

#define VC_SETTINGS_MAGIC          0x5643U /* 'VC' */
#define VC_SETTINGS_SCHEMA_VERSION 1U

struct vc_settings_header {
	uint16_t magic;
	uint16_t version;
};

struct vc_settings_sys_blob {
	struct vc_settings_header hdr;
	struct vc_system_config payload;
};

struct vc_settings_ch_cfg_blob {
	struct vc_settings_header hdr;
	struct vc_channel_config payload;
};

struct vc_settings_ch_cal_blob {
	struct vc_settings_header hdr;
	struct vc_channel_cal_config payload;
};

struct settings_read_ctx {
	void *dst;
	size_t len;
	bool found;
	bool incompatible;
};

/* Zephyr settings callback: read exactly ctx->len bytes into ctx->dst. */
static int settings_direct_loader(const char *name, size_t len,
				  settings_read_cb read_cb, void *cb_arg,
				  void *param)
{
	struct settings_read_ctx *ctx = param;

	ARG_UNUSED(name);

	/* Pre-v4 unversioned records or future mismatched record sizes cleanly
	 * fall back to factory defaults rather than reporting a storage fault. */
	if (len != ctx->len) {
		ctx->incompatible = true;
		return 0;
	}

	if (read_cb(cb_arg, ctx->dst, len) < 0) {
		return -EIO;
	}

	ctx->found = true;
	return 0;
}

/* Load a settings envelope directly into a buffer; returns -ENOENT if absent
 * or schema-incompatible. */
static int settings_load_envelope(const char *key, void *dst, size_t len)
{
	struct settings_read_ctx ctx = {
		.dst = dst,
		.len = len,
		.found = false,
		.incompatible = false,
	};
	int rc = settings_load_subtree_direct(key, settings_direct_loader, &ctx);

	if (rc < 0) {
		return rc;
	}
	if (ctx.incompatible || !ctx.found) {
		return -ENOENT;
	}
	const struct vc_settings_header *hdr = dst;

	if (hdr->magic != VC_SETTINGS_MAGIC ||
	    hdr->version != VC_SETTINGS_SCHEMA_VERSION) {
		return -ENOENT;
	}
	return 0;
}

/* Persist system config to NVS key "vc/sys". */
static int settings_save_sys(const struct vc_system_config *cfg)
{
	struct vc_settings_sys_blob blob = {
		.hdr = { .magic = VC_SETTINGS_MAGIC, .version = VC_SETTINGS_SCHEMA_VERSION },
		.payload = *cfg,
	};

	return settings_save_one("vc/sys", &blob, sizeof(blob));
}

/* Load system config from NVS key "vc/sys". */
static int settings_load_sys(struct vc_system_config *cfg)
{
	struct vc_settings_sys_blob blob;
	int rc = settings_load_envelope("vc/sys", &blob, sizeof(blob));

	if (rc == 0) {
		*cfg = blob.payload;
	}
	return rc;
}

/* Persist channel operational config to "vc/chN/cfg". */
static int settings_save_ch_cfg(uint8_t ch, const struct vc_channel_config *cfg)
{
	struct vc_settings_ch_cfg_blob blob = {
		.hdr = { .magic = VC_SETTINGS_MAGIC, .version = VC_SETTINGS_SCHEMA_VERSION },
		.payload = *cfg,
	};
	char key[16];

	snprintk(key, sizeof(key), "vc/ch%u/cfg", ch);
	return settings_save_one(key, &blob, sizeof(blob));
}

/* Load channel operational config from "vc/chN/cfg". */
static int settings_load_ch_cfg(uint8_t ch, struct vc_channel_config *cfg)
{
	struct vc_settings_ch_cfg_blob blob;
	char key[16];
	int rc;

	snprintk(key, sizeof(key), "vc/ch%u/cfg", ch);
	rc = settings_load_envelope(key, &blob, sizeof(blob));
	if (rc == 0) {
		*cfg = blob.payload;
	}
	return rc;
}

/* Persist channel calibration config to "vc/chN/cal". */
static int settings_save_ch_cal(uint8_t ch, const struct vc_channel_cal_config *cal)
{
	struct vc_settings_ch_cal_blob blob = {
		.hdr = { .magic = VC_SETTINGS_MAGIC, .version = VC_SETTINGS_SCHEMA_VERSION },
		.payload = *cal,
	};
	char key[16];

	snprintk(key, sizeof(key), "vc/ch%u/cal", ch);
	return settings_save_one(key, &blob, sizeof(blob));
}

/* Load channel calibration config from "vc/chN/cal". */
static int settings_load_ch_cal(uint8_t ch, struct vc_channel_cal_config *cal)
{
	struct vc_settings_ch_cal_blob blob;
	char key[16];
	int rc;

	snprintk(key, sizeof(key), "vc/ch%u/cal", ch);
	rc = settings_load_envelope(key, &blob, sizeof(blob));
	if (rc == 0) {
		*cal = blob.payload;
	}
	return rc;
}

/* Delete all vc settings keys (system config + all channel config/cal). */
static int settings_erase(void)
{
	(void)settings_delete("vc/sys");
	for (uint8_t ch = 0; ch < VC_MAX_CHANNELS; ch++) {
		char key[16];

		snprintk(key, sizeof(key), "vc/ch%u/cfg", ch);
		(void)settings_delete(key);
		snprintk(key, sizeof(key), "vc/ch%u/cal", ch);
		(void)settings_delete(key);
	}
	return 0;
}

const struct vc_storage_backend vc_settings_storage = {
	.save_system_config = settings_save_sys,
	.load_system_config = settings_load_sys,
	.save_channel_config = settings_save_ch_cfg,
	.load_channel_config = settings_load_ch_cfg,
	.save_channel_cal = settings_save_ch_cal,
	.load_channel_cal = settings_load_ch_cal,
	.erase_all = settings_erase,
};
