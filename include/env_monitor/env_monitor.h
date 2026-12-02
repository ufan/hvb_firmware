/*
 * Copyright (c) 2026 Jianwei
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef ENV_MONITOR_ENV_MONITOR_H
#define ENV_MONITOR_ENV_MONITOR_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Maximum configurable external environment sensor poll interval (seconds).
 * 0 pauses polling; 1..ENV_MONITOR_MAX_POLL_INTERVAL_S sets active cadence.
 */
#define ENV_MONITOR_MAX_POLL_INTERVAL_S 3600U

int env_monitor_get_poll_interval(uint16_t *interval_s);
int env_monitor_set_poll_interval(uint16_t interval_s);

#ifdef __cplusplus
}
#endif

#endif /* ENV_MONITOR_ENV_MONITOR_H */
