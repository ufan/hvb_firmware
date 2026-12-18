/*
 * Copyright (c) 2026 Jianwei
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#define DT_DRV_COMPAT ti_ads1232

#include <errno.h>
#include <zephyr/device.h>
#include <zephyr/drivers/adc.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/atomic.h>

LOG_MODULE_REGISTER(ads1232, CONFIG_ADC_LOG_LEVEL);

#ifdef CONFIG_ADS1232_INTERRUPT_DRIVEN
enum ads1232_async_state {
	ADS1232_ASYNC_IDLE = 0,
	ADS1232_ASYNC_WAITING,
	ADS1232_ASYNC_COMPLETING,
};

static K_THREAD_STACK_DEFINE(ads1232_workq_stack,
			     CONFIG_ADC_ADS1232_WORKQ_STACK_SIZE);
static struct k_work_q ads1232_workq;
static bool ads1232_workq_started;

static void ads1232_ensure_workq(void)
{
	if (!ads1232_workq_started) {
		k_work_queue_init(&ads1232_workq);
		k_work_queue_start(
			&ads1232_workq, ads1232_workq_stack,
			K_THREAD_STACK_SIZEOF(ads1232_workq_stack),
			K_PRIO_PREEMPT(CONFIG_ADC_ADS1232_WORKQ_PRIORITY),
			NULL);
		k_thread_name_set(&ads1232_workq.thread, "ads1232_wq");
		ads1232_workq_started = true;
	}
}
#endif

struct ads1232_config {
	struct gpio_dt_spec drdy;
	struct gpio_dt_spec sclk;
	struct gpio_dt_spec pwdn;
	struct gpio_dt_spec a0;
	struct gpio_dt_spec a1;
	struct gpio_dt_spec gain0;
	struct gpio_dt_spec gain1;
	uint8_t init_gain;
	bool runtime_gain;
};

struct ads1232_data {
	struct k_mutex lock;
	const struct device *dev;
	int last_ch;
#ifdef CONFIG_ADS1232_INTERRUPT_DRIVEN
	struct gpio_callback drdy_cb;
	struct k_work async_work;
	struct k_work_delayable timeout_work;
	struct k_poll_signal *async_signal;
	const struct adc_sequence *async_seq;
	atomic_t async_state;
	uint8_t async_ch;
#endif
};

static enum adc_gain ads1232_int_to_gain(int g)
{
	switch (g) {
	case 2:   return ADC_GAIN_2;
	default:  return ADC_GAIN_1;
	}
}

static void ads1232_set_gain_gpios(const struct ads1232_config *cfg, enum adc_gain gain)
{
	if (!cfg->gain0.port || !cfg->gain1.port) {
		return;
	}

	switch (gain) {
	case ADC_GAIN_2:
		gpio_pin_set_dt(&cfg->gain0, 1);
		break;
	default:
		gpio_pin_set_dt(&cfg->gain0, 0);
		break;
	}
	gpio_pin_set_dt(&cfg->gain1, 0);
}

static int ads1232_channel_setup(const struct device *dev,
				 const struct adc_channel_cfg *channel_cfg)
{
	const struct ads1232_config *cfg = dev->config;

	if (channel_cfg->channel_id > 1) {
		return -EINVAL;
	}

	if (cfg->runtime_gain) {
		ads1232_set_gain_gpios(cfg, channel_cfg->gain);
	}

	return 0;
}

static int32_t ads1232_bitbang_read(const struct ads1232_config *cfg)
{
	int32_t val = 0;

	/*
	 * Lock IRQs strictly around each ~1-2 us SCLK HIGH pulse so a preempting
	 * ISR can never hold SCLK HIGH >= 100 us (which enters ADS1232 power-down,
	 * datasheet §7.4.4). IRQs stay enabled while SCLK is LOW between bits,
	 * keeping interrupt latency well below a single 115200-baud UART byte.
	 */
	for (int i = 0; i < 24; i++) {
		unsigned int key = irq_lock();

		gpio_pin_set_dt(&cfg->sclk, 1);
		k_busy_wait(1);
		val = (val << 1) |
		      gpio_pin_get_raw(cfg->drdy.port, cfg->drdy.pin);
		gpio_pin_set_dt(&cfg->sclk, 0);
		irq_unlock(key);
		k_busy_wait(1);
	}

	/* Exactly one extra clock forces DRDY/DOUT high (Figure 7-10).
	 * Never retry this clock: the falling edge of clock 26 starts offset
	 * calibration (§7.4.1) and stalls conversions for up to 801 ms.
	 */
	{
		unsigned int key = irq_lock();

		gpio_pin_set_dt(&cfg->sclk, 1);
		k_busy_wait(1);
		gpio_pin_set_dt(&cfg->sclk, 0);
		irq_unlock(key);
	}
	k_busy_wait(1);

	/* Sign-extend 24-bit two's complement to 32-bit */
	if (val & BIT(23)) {
		val |= (int32_t)0xFF000000;
	}

	return val;
}

static void ads1232_hw_reset(const struct ads1232_config *cfg)
{
	if (!cfg->pwdn.port) {
		return;
	}

	/*
	 * ADS1232 §7.4.4 / §7.4.5 reset pulse: keep SCLK low, assert ~PWDN
	 * (physical LOW, logical 1 for GPIO_ACTIVE_LOW) for >= 26 us, then
	 * release to normal operation (physical HIGH, logical 0).
	 */
	gpio_pin_set_dt(&cfg->sclk, 0);
	gpio_pin_set_dt(&cfg->pwdn, 1);
	k_busy_wait(30);
	gpio_pin_set_dt(&cfg->pwdn, 0);
}

static int ads1232_read_one(struct ads1232_data *data,
			    const struct ads1232_config *cfg, int ch,
			    int32_t *out)
{
	int timeout;

	if (cfg->a0.port) {
		bool mux_changed = (data->last_ch != ch);

		gpio_pin_set_dt(&cfg->a0, ch);
		data->last_ch = ch;
		if (mux_changed && gpio_pin_get_dt(&cfg->drdy)) {
			/* Flush stale conversion from previous MUX channel before awaiting settled DRDY. */
			(void)ads1232_bitbang_read(cfg);
		}
	}

	timeout = 600;
	while (!gpio_pin_get_dt(&cfg->drdy) && timeout > 0) {
		k_sleep(K_MSEC(1));
		timeout--;
	}
	if (timeout == 0) {
		LOG_ERR("ch%d DRDY timeout", ch);
		ads1232_hw_reset(cfg);
		return -ETIMEDOUT;
	}

	*out = ads1232_bitbang_read(cfg);
	return 0;
}

static int ads1232_read(const struct device *dev,
			const struct adc_sequence *sequence)
{
	const struct ads1232_config *cfg = dev->config;
	struct ads1232_data *data = dev->data;
	int32_t *buf = (int32_t *)sequence->buffer;
	int num_ch;
	int ret;

	if (sequence->channels == 0 || (sequence->channels & ~(BIT(0) | BIT(1)))) {
		return -EINVAL;
	}

	num_ch = !!(sequence->channels & BIT(0)) + !!(sequence->channels & BIT(1));
	if (sequence->buffer_size < num_ch * sizeof(int32_t)) {
		return -ENOMEM;
	}

	k_mutex_lock(&data->lock, K_FOREVER);
#ifdef CONFIG_ADS1232_INTERRUPT_DRIVEN
	if (data->async_seq != NULL) {
		ret = -EBUSY;
		goto unlock;
	}
#endif

	if (sequence->channels & BIT(0)) {
		ret = ads1232_read_one(data, cfg, 0, buf++);
		if (ret < 0) {
			goto unlock;
		}
	}

	if (sequence->channels & BIT(1)) {
		ret = ads1232_read_one(data, cfg, 1, buf++);
		if (ret < 0) {
			goto unlock;
		}
	}

	ret = 0;
unlock:
	k_mutex_unlock(&data->lock);
	return ret;
}

/* ---- Interrupt-driven mode (adc_read_async) ---- */

#ifdef CONFIG_ADS1232_INTERRUPT_DRIVEN

static void ads1232_async_work_handler(struct k_work *work)
{
	struct ads1232_data *data = CONTAINER_OF(work, struct ads1232_data, async_work);
	const struct ads1232_config *cfg = data->dev->config;
	struct k_poll_signal *signal;
	const struct adc_sequence *sequence;
	int32_t *buf;
	int ret = 0;

	k_mutex_lock(&data->lock, K_FOREVER);
	k_work_cancel_delayable(&data->timeout_work);
	sequence = data->async_seq;
	signal = data->async_signal;

	if (sequence != NULL) {
		buf = (int32_t *)sequence->buffer;
		*buf = ads1232_bitbang_read(cfg);
		data->async_seq = NULL;
		data->async_signal = NULL;
		atomic_set(&data->async_state, ADS1232_ASYNC_IDLE);
	}

	k_mutex_unlock(&data->lock);

	if (signal != NULL) {
		k_poll_signal_raise(signal, ret);
	}
}

static void ads1232_timeout_work_handler(struct k_work *work)
{
	struct k_work_delayable *dwork = k_work_delayable_from_work(work);
	struct ads1232_data *data =
		CONTAINER_OF(dwork, struct ads1232_data, timeout_work);
	const struct ads1232_config *cfg = data->dev->config;
	struct k_poll_signal *signal = NULL;

	if (!atomic_cas(&data->async_state, ADS1232_ASYNC_WAITING,
			ADS1232_ASYNC_COMPLETING)) {
		return;
	}

	gpio_pin_interrupt_configure_dt(&cfg->drdy, GPIO_INT_DISABLE);

	k_mutex_lock(&data->lock, K_FOREVER);
	if (data->async_seq != NULL) {
		signal = data->async_signal;
		data->async_seq = NULL;
		data->async_signal = NULL;
		atomic_set(&data->async_state, ADS1232_ASYNC_IDLE);
		LOG_DBG("%s ch%u async DRDY timeout (%u ms), resetting",
			data->dev->name, data->async_ch,
			CONFIG_ADC_ADS1232_ASYNC_TIMEOUT_MS);
		ads1232_hw_reset(cfg);
	}
	k_mutex_unlock(&data->lock);

	if (signal != NULL) {
		k_poll_signal_raise(signal, -ETIMEDOUT);
	}
}

static void ads1232_drdy_isr(const struct device *port,
			     struct gpio_callback *cb,
			     gpio_port_pins_t pins)
{
	struct ads1232_data *data = CONTAINER_OF(cb, struct ads1232_data, drdy_cb);
	const struct ads1232_config *cfg = data->dev->config;

	ARG_UNUSED(port);
	ARG_UNUSED(pins);

	gpio_pin_interrupt_configure_dt(&cfg->drdy, GPIO_INT_DISABLE);
	if (atomic_cas(&data->async_state, ADS1232_ASYNC_WAITING,
		       ADS1232_ASYNC_COMPLETING)) {
		k_work_submit_to_queue(&ads1232_workq, &data->async_work);
	}
}

static int ads1232_read_async(const struct device *dev,
			      const struct adc_sequence *sequence,
			      struct k_poll_signal *async)
{
	const struct ads1232_config *cfg = dev->config;
	struct ads1232_data *data = dev->data;
	int ch;

	if (sequence->channels == 0 || (sequence->channels & ~(BIT(0) | BIT(1)))) {
		return -EINVAL;
	}

	if ((sequence->channels & (BIT(0) | BIT(1))) == (BIT(0) | BIT(1))) {
		return -ENOTSUP;
	}

	if (sequence->buffer_size < sizeof(int32_t)) {
		return -ENOMEM;
	}

	k_mutex_lock(&data->lock, K_FOREVER);
	if (data->async_seq != NULL) {
		k_mutex_unlock(&data->lock);
		return -EBUSY;
	}

	if (sequence->channels & BIT(0)) {
		ch = 0;
	} else {
		ch = 1;
	}

	if (cfg->a0.port) {
		gpio_pin_set_dt(&cfg->a0, ch);
	}
	data->last_ch = ch;

	data->async_ch = ch;
	data->async_signal = async;
	data->async_seq = sequence;

	if (async != NULL) {
		k_poll_signal_reset(async);
	}

	/*
	 * If DRDY is already low, a previous edge was missed (e.g. at
	 * startup or after an A0 channel change).  Read and discard the
	 * stale data so the 25th SCLK resets DRDY to high.  The ADC then
	 * starts a fresh conversion on the channel we just selected; the
	 * next DRDY falling edge fires the ISR normally.  Without this
	 * recovery the edge-triggered ISR never fires and the system
	 * deadlocks in a timeout loop.
	 *
	 * Note: with GPIO_ACTIVE_LOW, gpio_pin_get_dt() returns 1 when the
	 * physical pin is LOW (= DRDY asserted / data ready).
	 */
	if (gpio_pin_get_dt(&cfg->drdy)) {
		(void)ads1232_bitbang_read(cfg);
	}

	atomic_set(&data->async_state, ADS1232_ASYNC_WAITING);
	gpio_pin_interrupt_configure_dt(&cfg->drdy, GPIO_INT_EDGE_TO_ACTIVE);

	/*
	 * Race guard: DRDY might have fallen in the ~1us window between the
	 * stale check above and arming the interrupt.  If it is already LOW
	 * now, the edge-triggered ISR will never fire.  Claim completion
	 * atomically against the ISR and submit async_work directly; otherwise
	 * arm the bounded watchdog so a missing DRDY never wedges in -EBUSY.
	 */
	if (gpio_pin_get_dt(&cfg->drdy)) {
		if (atomic_cas(&data->async_state, ADS1232_ASYNC_WAITING,
			       ADS1232_ASYNC_COMPLETING)) {
			gpio_pin_interrupt_configure_dt(&cfg->drdy,
							GPIO_INT_DISABLE);
			k_work_submit_to_queue(&ads1232_workq,
					       &data->async_work);
		}
	} else {
		k_work_reschedule_for_queue(
			&ads1232_workq, &data->timeout_work,
			K_MSEC(CONFIG_ADC_ADS1232_ASYNC_TIMEOUT_MS));
	}

	k_mutex_unlock(&data->lock);

	return 0;
}

#endif /* CONFIG_ADS1232_INTERRUPT_DRIVEN */

/* ---- Device init ---- */

static int ads1232_init(const struct device *dev)
{
	const struct ads1232_config *cfg = dev->config;
	struct ads1232_data *data = dev->data;
	int ret;

	k_mutex_init(&data->lock);
	data->dev = dev;
	data->last_ch = 0;
#ifdef CONFIG_ADS1232_INTERRUPT_DRIVEN
	ads1232_ensure_workq();
	k_work_init(&data->async_work, ads1232_async_work_handler);
	k_work_init_delayable(&data->timeout_work, ads1232_timeout_work_handler);
	data->async_signal = NULL;
	data->async_seq = NULL;
	atomic_set(&data->async_state, ADS1232_ASYNC_IDLE);
	data->async_ch = 0;
#endif

	if (!gpio_is_ready_dt(&cfg->drdy) || !gpio_is_ready_dt(&cfg->sclk) ||
	    !gpio_is_ready_dt(&cfg->pwdn)) {
		LOG_ERR("Required ADS1232 GPIO port not ready");
		return -ENODEV;
	}
	if ((cfg->gain0.port && !gpio_is_ready_dt(&cfg->gain0)) ||
	    (cfg->gain1.port && !gpio_is_ready_dt(&cfg->gain1)) ||
	    (cfg->a0.port && !gpio_is_ready_dt(&cfg->a0)) ||
	    (cfg->a1.port && !gpio_is_ready_dt(&cfg->a1))) {
		LOG_ERR("Optional ADS1232 GPIO port not ready");
		return -ENODEV;
	}

	ret = gpio_pin_configure_dt(&cfg->sclk, GPIO_OUTPUT_INACTIVE);
	if (ret < 0) {
		return ret;
	}
	ret = gpio_pin_configure_dt(&cfg->pwdn, GPIO_OUTPUT_INACTIVE);
	if (ret < 0) {
		return ret;
	}
	ret = gpio_pin_configure_dt(&cfg->drdy, GPIO_INPUT);
	if (ret < 0) {
		return ret;
	}

	if (cfg->gain0.port) {
		gpio_pin_configure_dt(&cfg->gain0, GPIO_OUTPUT_INACTIVE);
	}
	if (cfg->gain1.port) {
		gpio_pin_configure_dt(&cfg->gain1, GPIO_OUTPUT_INACTIVE);
	}
	if (cfg->a0.port) {
		gpio_pin_configure_dt(&cfg->a0, GPIO_OUTPUT_INACTIVE);
	}
	if (cfg->a1.port) {
		gpio_pin_configure_dt(&cfg->a1, GPIO_OUTPUT_INACTIVE);
	}

	/*
	 * Power-up sequence §7.4.5, Table 7-13.
	 */
	gpio_pin_set_dt(&cfg->pwdn, 1);
	k_busy_wait(100);
	gpio_pin_set_dt(&cfg->pwdn, 0);
	k_busy_wait(30);
	gpio_pin_set_dt(&cfg->pwdn, 1);
	k_busy_wait(30);
	gpio_pin_set_dt(&cfg->pwdn, 0);

	ads1232_set_gain_gpios(cfg, ads1232_int_to_gain(cfg->init_gain));

#ifdef CONFIG_ADS1232_INTERRUPT_DRIVEN
	gpio_init_callback(&data->drdy_cb, ads1232_drdy_isr, BIT(cfg->drdy.pin));
	gpio_add_callback(cfg->drdy.port, &data->drdy_cb);
#endif

	LOG_DBG("%s ready", dev->name);
	return 0;
}

static const struct adc_driver_api ads1232_api = {
	.channel_setup = ads1232_channel_setup,
	.read          = ads1232_read,
#ifdef CONFIG_ADS1232_INTERRUPT_DRIVEN
	.read_async    = ads1232_read_async,
#endif
	.ref_internal  = 5000,
};

#define ADS1232_INIT(n)							\
	static struct ads1232_data ads1232_data_##n;			\
	static const struct ads1232_config ads1232_config_##n = {	\
		.drdy  = GPIO_DT_SPEC_INST_GET(n, drdy_gpios),		\
		.sclk  = GPIO_DT_SPEC_INST_GET(n, sclk_gpios),		\
		.pwdn  = GPIO_DT_SPEC_INST_GET(n, pwdn_gpios),		\
		.a0    = GPIO_DT_SPEC_INST_GET_OR(n, a0_gpios, {0}),	\
		.a1    = GPIO_DT_SPEC_INST_GET_OR(n, a1_gpios, {0}),	\
		.gain0 = GPIO_DT_SPEC_INST_GET_OR(n, gain0_gpios, {0}),\
		.gain1 = GPIO_DT_SPEC_INST_GET_OR(n, gain1_gpios, {0}),\
		.init_gain = DT_INST_PROP(n, gain),			\
		.runtime_gain = DT_INST_PROP(n, runtime_gain),		\
	};								\
									\
	DEVICE_DT_INST_DEFINE(n, ads1232_init, NULL,			\
		&ads1232_data_##n, &ads1232_config_##n,			\
		POST_KERNEL, CONFIG_ADC_INIT_PRIORITY,			\
		&ads1232_api);

DT_INST_FOREACH_STATUS_OKAY(ADS1232_INIT)
