/*
 * Copyright (c) 2026 Jianwei
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#define DT_DRV_COMPAT jianwei_fake_env_sensor

#include <errno.h>

#include <zephyr/device.h>
#include <zephyr/drivers/sensor.h>
#include <zephyr/kernel.h>

#include "fake_env_sensor.h"

struct fake_env_sensor_data {
	struct k_spinlock lock;
	int init_rc;
	int fetch_rc;
	uint32_t init_count;
	uint32_t fetch_count;
	struct sensor_value temp;
	struct sensor_value hum;
	struct sensor_value press;
};

static int fake_env_sample_fetch(const struct device *dev,
				 enum sensor_channel chan)
{
	struct fake_env_sensor_data *data = dev->data;
	k_spinlock_key_t key = k_spin_lock(&data->lock);
	int rc;

	ARG_UNUSED(chan);

	data->fetch_count++;
	rc = data->fetch_rc;
	k_spin_unlock(&data->lock, key);
	return rc;
}

static int fake_env_channel_get(const struct device *dev,
				enum sensor_channel chan,
				struct sensor_value *val)
{
	struct fake_env_sensor_data *data = dev->data;
	k_spinlock_key_t key = k_spin_lock(&data->lock);
	int rc = 0;

	switch (chan) {
	case SENSOR_CHAN_AMBIENT_TEMP:
		*val = data->temp;
		break;
	case SENSOR_CHAN_HUMIDITY:
		*val = data->hum;
		break;
	case SENSOR_CHAN_PRESS:
		*val = data->press;
		break;
	default:
		rc = -ENOTSUP;
		break;
	}

	k_spin_unlock(&data->lock, key);
	return rc;
}

static int fake_env_init(const struct device *dev)
{
	struct fake_env_sensor_data *data = dev->data;
	k_spinlock_key_t key = k_spin_lock(&data->lock);
	int rc;

	data->init_count++;
	rc = data->init_rc;
	k_spin_unlock(&data->lock, key);
	return rc;
}

static const struct sensor_driver_api fake_env_api = {
	.sample_fetch = fake_env_sample_fetch,
	.channel_get = fake_env_channel_get,
};

void fake_env_sensor_set_init_result(const struct device *dev, int rc)
{
	struct fake_env_sensor_data *data = dev->data;
	k_spinlock_key_t key = k_spin_lock(&data->lock);

	data->init_rc = rc;
	k_spin_unlock(&data->lock, key);
}

void fake_env_sensor_set_fetch_result(const struct device *dev, int rc)
{
	struct fake_env_sensor_data *data = dev->data;
	k_spinlock_key_t key = k_spin_lock(&data->lock);

	data->fetch_rc = rc;
	k_spin_unlock(&data->lock, key);
}

void fake_env_sensor_set_values(const struct device *dev,
				struct sensor_value temp,
				struct sensor_value hum,
				struct sensor_value press)
{
	struct fake_env_sensor_data *data = dev->data;
	k_spinlock_key_t key = k_spin_lock(&data->lock);

	data->temp = temp;
	data->hum = hum;
	data->press = press;
	k_spin_unlock(&data->lock, key);
}

uint32_t fake_env_sensor_get_init_count(const struct device *dev)
{
	struct fake_env_sensor_data *data = dev->data;
	k_spinlock_key_t key = k_spin_lock(&data->lock);
	uint32_t c = data->init_count;

	k_spin_unlock(&data->lock, key);
	return c;
}

uint32_t fake_env_sensor_get_fetch_count(const struct device *dev)
{
	struct fake_env_sensor_data *data = dev->data;
	k_spinlock_key_t key = k_spin_lock(&data->lock);
	uint32_t c = data->fetch_count;

	k_spin_unlock(&data->lock, key);
	return c;
}

void fake_env_sensor_reset_counts(const struct device *dev)
{
	struct fake_env_sensor_data *data = dev->data;
	k_spinlock_key_t key = k_spin_lock(&data->lock);

	data->init_count = 0U;
	data->fetch_count = 0U;
	k_spin_unlock(&data->lock, key);
}

#define FAKE_ENV_SENSOR_DEFINE(inst) \
	static struct fake_env_sensor_data fake_env_data_##inst = { \
		.init_rc = DT_INST_PROP(inst, init_fail) ? -EIO : 0, \
		.fetch_rc = 0, \
		.temp = { 25, 400000 }, \
		.hum = { 48, 700000 }, \
		.press = { 101, 325000 }, \
	}; \
	SENSOR_DEVICE_DT_INST_DEFINE(inst, fake_env_init, NULL, \
				     &fake_env_data_##inst, NULL, \
				     POST_KERNEL, CONFIG_SENSOR_INIT_PRIORITY, \
				     &fake_env_api);

DT_INST_FOREACH_STATUS_OKAY(FAKE_ENV_SENSOR_DEFINE)
