/*
 * Copyright (c) 2026 Jianwei
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef TESTS_FAKE_ENV_SENSOR_H
#define TESTS_FAKE_ENV_SENSOR_H

#include <stdint.h>

#include <zephyr/device.h>
#include <zephyr/drivers/sensor.h>

void fake_env_sensor_set_init_result(const struct device *dev, int rc);
void fake_env_sensor_set_fetch_result(const struct device *dev, int rc);
void fake_env_sensor_set_values(const struct device *dev,
				struct sensor_value temp,
				struct sensor_value hum,
				struct sensor_value press);
uint32_t fake_env_sensor_get_init_count(const struct device *dev);
uint32_t fake_env_sensor_get_fetch_count(const struct device *dev);
void fake_env_sensor_reset_counts(const struct device *dev);

#endif /* TESTS_FAKE_ENV_SENSOR_H */
