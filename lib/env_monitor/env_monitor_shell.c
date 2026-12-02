/*
 * Copyright (c) 2026 Jianwei
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <errno.h>
#include <stdlib.h>

#include <zephyr/kernel.h>
#include <zephyr/shell/shell.h>

#include "env_monitor/env_monitor.h"
#include "reg_store/reg_catalog.h"
#include "reg_store/reg_map.h"
#include "reg_store/reg_schema.h"

static int cmd_env_status(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);

	union reg_value temp = {};
	union reg_value hum = {};
	union reg_value press = {};
	union reg_value status = {};
	union reg_value interval = {};

	if (reg_read(REG_ENV_MONITOR_ID(REG_ENV_MONITOR_FIELD_EXT_ENV_TEMPERATURE),
		     &temp) != REG_OK ||
	    reg_read(REG_ENV_MONITOR_ID(REG_ENV_MONITOR_FIELD_EXT_ENV_HUMIDITY),
		     &hum) != REG_OK ||
	    reg_read(REG_ENV_MONITOR_ID(REG_ENV_MONITOR_FIELD_EXT_ENV_PRESSURE),
		     &press) != REG_OK ||
	    reg_read(REG_ENV_MONITOR_ID(REG_ENV_MONITOR_FIELD_EXT_ENV_STATUS),
		     &status) != REG_OK ||
	    reg_read(REG_ENV_MONITOR_ID(REG_ENV_MONITOR_FIELD_EXT_ENV_POLL_INTERVAL),
		     &interval) != REG_OK) {
		shell_error(sh, "failed to read env_monitor registers");
		return -EIO;
	}

	uint16_t st = status.u16;

	shell_print(sh, "status:   0x%04x [%s%s%s%s%s%s]", st,
		    (st & EXT_ENV_STATUS_PRESENT) ? "PRESENT " : "",
		    (st & EXT_ENV_STATUS_VALID) ? "VALID " : "",
		    (st & EXT_ENV_STATUS_STALE) ? "STALE " : "",
		    (st & EXT_ENV_STATUS_FAULT) ? "FAULT " : "",
		    (st & EXT_ENV_STATUS_PAUSED) ? "PAUSED" : "",
		    (st == 0U) ? "ABSENT" : "");

	if (temp.s16 == ENV_TEMP_INVALID_RAW) {
		shell_print(sh, "temp:     N/A");
	} else {
		int t_abs = abs((int)temp.s16);

		shell_print(sh, "temp:     %s%d.%d C",
			    temp.s16 < 0 ? "-" : "", t_abs / 10, t_abs % 10);
	}

	if (hum.u16 == ENV_HUMIDITY_INVALID_RAW) {
		shell_print(sh, "humid:    N/A");
	} else {
		shell_print(sh, "humid:    %u.%u %%RH",
			    hum.u16 / 10U, hum.u16 % 10U);
	}

	if (press.u16 == ENV_PRESSURE_INVALID_RAW) {
		shell_print(sh, "pressure: N/A");
	} else {
		shell_print(sh, "pressure: %u.%u hPa",
			    press.u16 / 10U, press.u16 % 10U);
	}

	if (interval.u16 == 0U) {
		shell_print(sh, "interval: paused (0 s)");
	} else {
		shell_print(sh, "interval: %u s", interval.u16);
	}

	return 0;
}

static int cmd_env_interval(const struct shell *sh, size_t argc, char **argv)
{
	union reg_value val = {};

	if (argc == 1) {
		if (reg_read(REG_ENV_MONITOR_ID(
				     REG_ENV_MONITOR_FIELD_EXT_ENV_POLL_INTERVAL),
			     &val) != REG_OK) {
			return -EIO;
		}
		if (val.u16 == 0U) {
			shell_print(sh, "interval: paused (0 s)");
		} else {
			shell_print(sh, "interval: %u s", val.u16);
		}
		return 0;
	}

	if (argc != 2) {
		shell_error(sh, "usage: env interval [0..%u]",
			    ENV_MONITOR_MAX_POLL_INTERVAL_S);
		return -EINVAL;
	}

	char *end = NULL;
	unsigned long parsed = strtoul(argv[1], &end, 10);

	if (end == argv[1] || *end != '\0' || parsed > ENV_MONITOR_MAX_POLL_INTERVAL_S) {
		shell_error(sh, "invalid interval '%s' (expected 0..%u)",
			    argv[1], ENV_MONITOR_MAX_POLL_INTERVAL_S);
		return -EINVAL;
	}

	val.u16 = (uint16_t)parsed;
	if (reg_write(REG_ENV_MONITOR_ID(REG_ENV_MONITOR_FIELD_EXT_ENV_POLL_INTERVAL),
		      val, K_NO_WAIT) != REG_OK) {
		shell_error(sh, "failed to set poll interval");
		return -EIO;
	}

	if (val.u16 == 0U) {
		shell_print(sh, "external env polling paused");
	} else {
		shell_print(sh, "external env poll interval set to %u s", val.u16);
	}
	return 0;
}

SHELL_STATIC_SUBCMD_SET_CREATE(sub_env,
	SHELL_CMD(status, NULL, "Show external environment sensor status",
		  cmd_env_status),
	SHELL_CMD_ARG(interval, NULL,
		      "Get/set poll interval in seconds (0=paused, 1..3600)",
		      cmd_env_interval, 1, 1),
	SHELL_SUBCMD_SET_END
);

SHELL_CMD_REGISTER(env, &sub_env, "External environment monitor", NULL);
