/*
 * Copyright (c) 2026 Jianwei
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <errno.h>
#include <zephyr/device.h>
#include <zephyr/drivers/adc.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/gpio/gpio_emul.h>
#include <zephyr/kernel.h>
#include <zephyr/ztest.h>

#define ADS_NODE DT_NODELABEL(ads1232_test)

static const struct device *const adc = DEVICE_DT_GET(ADS_NODE);
static const struct gpio_dt_spec drdy = GPIO_DT_SPEC_GET(ADS_NODE, drdy_gpios);
static const struct gpio_dt_spec sclk = GPIO_DT_SPEC_GET(ADS_NODE, sclk_gpios);
static const struct gpio_dt_spec pwdn = GPIO_DT_SPEC_GET(ADS_NODE, pwdn_gpios);

static struct gpio_callback sclk_cb;
static struct gpio_callback pwdn_cb;
static unsigned int rising_edges;
static unsigned int pwdn_low_edges;
static unsigned int pwdn_high_edges;
static uint32_t sample_bits;
static uint32_t second_sample_bits;
static bool force_high_after_data;
static bool reassert_drdy_after_flush;

static void ads_model_sclk_changed(const struct device *port,
				   struct gpio_callback *cb,
				   gpio_port_pins_t pins)
{
	int level;

	ARG_UNUSED(cb);
	ARG_UNUSED(pins);

	level = gpio_emul_output_get(port, sclk.pin);
	if (level != 1) {
		return;
	}

	rising_edges++;
	if (rising_edges <= 24U) {
		unsigned int shift = 24U - rising_edges;

		zassert_ok(gpio_emul_input_set(drdy.port, drdy.pin,
					       (sample_bits >> shift) & 1U));
	} else if (rising_edges == 25U) {
		if (reassert_drdy_after_flush) {
			zassert_ok(gpio_emul_input_set(drdy.port, drdy.pin, 0));
		} else if (force_high_after_data) {
			zassert_ok(gpio_emul_input_set(drdy.port, drdy.pin, 1));
		}
	} else if (reassert_drdy_after_flush && rising_edges <= 49U) {
		unsigned int shift = 49U - rising_edges;

		zassert_ok(gpio_emul_input_set(drdy.port, drdy.pin,
					       (second_sample_bits >> shift) & 1U));
	} else if (reassert_drdy_after_flush && rising_edges == 50U &&
		   force_high_after_data) {
		zassert_ok(gpio_emul_input_set(drdy.port, drdy.pin, 1));
	}
}

static void ads_model_pwdn_changed(const struct device *port,
				   struct gpio_callback *cb,
				   gpio_port_pins_t pins)
{
	int level;

	ARG_UNUSED(cb);
	ARG_UNUSED(pins);

	level = gpio_emul_output_get(port, pwdn.pin);
	if (level == 0) {
		pwdn_low_edges++;
	} else if (level == 1) {
		pwdn_high_edges++;
	}
}

static void *ads1232_setup(void)
{
	zassert_true(device_is_ready(adc));

	gpio_init_callback(&sclk_cb, ads_model_sclk_changed, BIT(sclk.pin));
	zassert_ok(gpio_add_callback(sclk.port, &sclk_cb));

	gpio_init_callback(&pwdn_cb, ads_model_pwdn_changed, BIT(pwdn.pin));
	zassert_ok(gpio_add_callback(pwdn.port, &pwdn_cb));
	return NULL;
}

static void ads1232_before(void *fixture)
{
	ARG_UNUSED(fixture);

	rising_edges = 0U;
	pwdn_low_edges = 0U;
	pwdn_high_edges = 0U;
	sample_bits = 0x123456U;
	second_sample_bits = 0U;
	force_high_after_data = true;
	reassert_drdy_after_flush = false;
	zassert_ok(gpio_emul_input_set(drdy.port, drdy.pin, 0));
}

ZTEST(ads1232, test_read_uses_exactly_25_clocks_when_dout_stays_low)
{
	struct adc_sequence sequence = { 0 };
	int32_t sample;

	force_high_after_data = false;
	sequence.channels = BIT(0);
	sequence.buffer = &sample;
	sequence.buffer_size = sizeof(sample);
	sequence.resolution = 24;

	zassert_ok(adc_read(adc, &sequence));
	zassert_equal(rising_edges, 25U,
		      "unexpected clocks can start offset calibration: %u",
		      rising_edges);
}

ZTEST(ads1232, test_read_returns_signed_24_bit_sample)
{
	struct adc_sequence sequence = { 0 };
	int32_t sample;

	sample_bits = 0x923456U;
	sequence.channels = BIT(0);
	sequence.buffer = &sample;
	sequence.buffer_size = sizeof(sample);
	sequence.resolution = 24;

	zassert_ok(adc_read(adc, &sequence));
	zassert_equal(sample, (int32_t)0xff923456);
	zassert_equal(rising_edges, 25U);
}

ZTEST(ads1232, test_read_async_timeout_resets_and_recovers_without_ebusy)
{
	struct adc_sequence sequence = { 0 };
	struct k_poll_signal sig;
	struct k_poll_event evt;
	unsigned int signaled = 0U;
	int result = 0;
	int32_t sample = 0;

	k_poll_signal_init(&sig);
	k_poll_event_init(&evt, K_POLL_TYPE_SIGNAL, K_POLL_MODE_NOTIFY_ONLY, &sig);

	/* Keep DRDY de-asserted (physical HIGH) so the first read times out. */
	zassert_ok(gpio_emul_input_set(drdy.port, drdy.pin, 1));
	pwdn_low_edges = 0U;
	pwdn_high_edges = 0U;

	sequence.channels = BIT(0);
	sequence.buffer = &sample;
	sequence.buffer_size = sizeof(sample);
	sequence.resolution = 24;

	zassert_ok(adc_read_async(adc, &sequence, &sig));
	zassert_ok(k_poll(&evt, 1, K_MSEC(CONFIG_ADC_ADS1232_ASYNC_TIMEOUT_MS + 500)));

	k_poll_signal_check(&sig, &signaled, &result);
	zassert_equal(signaled, 1U, "async signal must fire on DRDY timeout");
	zassert_equal(result, -ETIMEDOUT,
		      "async timeout must signal -ETIMEDOUT, got %d", result);
	zassert_equal(pwdn_low_edges, 1U,
		      "timeout recovery must assert ~PWDN low once");
	zassert_equal(pwdn_high_edges, 1U,
		      "timeout recovery must release ~PWDN high once");
	zassert_equal(gpio_emul_output_get(pwdn.port, pwdn.pin), 1,
		      "~PWDN must end HIGH (normal operation)");

	/* Verify driver is NOT wedged in -EBUSY: next read must succeed cleanly. */
	rising_edges = 0U;
	sample_bits = 0x345678U;
	evt.state = K_POLL_STATE_NOT_READY;
	k_poll_signal_reset(&sig);

	zassert_ok(adc_read_async(adc, &sequence, &sig),
		   "subsequent adc_read_async must not wedge with -EBUSY");

	/* Simulate DRDY falling edge for the recovered conversion. */
	k_msleep(10);
	zassert_ok(gpio_emul_input_set(drdy.port, drdy.pin, 0));

	zassert_ok(k_poll(&evt, 1, K_MSEC(500)));
	k_poll_signal_check(&sig, &signaled, &result);
	zassert_equal(signaled, 1U);
	zassert_equal(result, 0);
	zassert_equal(sample, 0x345678);
	zassert_equal(rising_edges, 25U);
}

ZTEST(ads1232, test_read_async_normal_cancels_timeout_cleanly)
{
	struct adc_sequence sequence = { 0 };
	struct k_poll_signal sig;
	struct k_poll_event evt;
	unsigned int signaled = 0U;
	int result = 0;
	int32_t sample = 0;

	k_poll_signal_init(&sig);
	k_poll_event_init(&evt, K_POLL_TYPE_SIGNAL, K_POLL_MODE_NOTIFY_ONLY, &sig);

	zassert_ok(gpio_emul_input_set(drdy.port, drdy.pin, 1));
	pwdn_low_edges = 0U;
	pwdn_high_edges = 0U;
	sample_bits = 0xabcdefU;

	sequence.channels = BIT(1);
	sequence.buffer = &sample;
	sequence.buffer_size = sizeof(sample);
	sequence.resolution = 24;

	zassert_ok(adc_read_async(adc, &sequence, &sig));
	k_msleep(10);
	zassert_ok(gpio_emul_input_set(drdy.port, drdy.pin, 0));

	zassert_ok(k_poll(&evt, 1, K_MSEC(500)));
	k_poll_signal_check(&sig, &signaled, &result);
	zassert_equal(signaled, 1U);
	zassert_equal(result, 0);
	zassert_equal(sample, (int32_t)0xffabcdef);
	zassert_equal(rising_edges, 25U);

	/* Ensure cancelled timeout work never fires spuriously later. */
	k_poll_signal_reset(&sig);
	k_msleep(CONFIG_ADC_ADS1232_ASYNC_TIMEOUT_MS + 50);
	k_poll_signal_check(&sig, &signaled, &result);
	zassert_equal(signaled, 0U, "cancelled timeout must not fire spuriously");
	zassert_equal(pwdn_low_edges, 0U, "normal read must not pulse ~PWDN");

	/* Restore MUX to CH0 so subsequent BIT(0) sync tests start on CH0. */
	rising_edges = 0U;
	sample_bits = 0x123456U;
	second_sample_bits = 0x123456U;
	reassert_drdy_after_flush = true;
	zassert_ok(gpio_emul_input_set(drdy.port, drdy.pin, 0));
	sequence.channels = BIT(0);
	zassert_ok(adc_read(adc, &sequence));
}

ZTEST(ads1232, test_read_sync_mux_switch_flushes_stale_drdy)
{
	struct adc_sequence sequence = { 0 };
	int32_t sample = 0;

	/* Ensure starting channel is CH0. */
	sequence.channels = BIT(0);
	sequence.buffer = &sample;
	sequence.buffer_size = sizeof(sample);
	sequence.resolution = 24;
	zassert_ok(adc_read(adc, &sequence));

	/* Pre-assert stale CH0 DRDY, then switch to CH1: must flush 25 clocks + read 25 clocks. */
	rising_edges = 0U;
	sample_bits = 0x111111U;
	second_sample_bits = 0x654321U;
	reassert_drdy_after_flush = true;
	zassert_ok(gpio_emul_input_set(drdy.port, drdy.pin, 0));

	sequence.channels = BIT(1);
	zassert_ok(adc_read(adc, &sequence));
	zassert_equal(sample, 0x654321);
	zassert_equal(rising_edges, 50U);

	/* Switch back CH1 -> CH0 (also verifies reverse flush and leaves MUX on CH0). */
	rising_edges = 0U;
	sample_bits = 0x222222U;
	second_sample_bits = 0x333333U;
	zassert_ok(gpio_emul_input_set(drdy.port, drdy.pin, 0));

	sequence.channels = BIT(0);
	zassert_ok(adc_read(adc, &sequence));
	zassert_equal(sample, 0x333333);
	zassert_equal(rising_edges, 50U);
}

static struct k_sem sys_wq_entered;
static struct k_sem sys_wq_release;
static struct k_work sys_wq_blocker;

static void sys_wq_blocker_handler(struct k_work *work)
{
	ARG_UNUSED(work);

	k_sem_give(&sys_wq_entered);
	(void)k_sem_take(&sys_wq_release, K_MSEC(2000));
}

ZTEST(ads1232, test_read_async_not_blocked_by_sys_workq)
{
	struct adc_sequence sequence = { 0 };
	struct k_poll_signal sig;
	struct k_poll_event evt;
	unsigned int signaled = 0U;
	int result = 0;
	int32_t sample = 0;

	k_sem_init(&sys_wq_entered, 0, 1);
	k_sem_init(&sys_wq_release, 0, 1);
	k_work_init(&sys_wq_blocker, sys_wq_blocker_handler);

	k_poll_signal_init(&sig);
	k_poll_event_init(&evt, K_POLL_TYPE_SIGNAL, K_POLL_MODE_NOTIFY_ONLY, &sig);

	zassert_ok(gpio_emul_input_set(drdy.port, drdy.pin, 1));
	sample_bits = 0x13579bU;

	/* Hold k_sys_work_q busy (like a synchronous Modbus command) while
	 * triggering an async ADS1232 conversion. */
	k_work_submit(&sys_wq_blocker);
	zassert_ok(k_sem_take(&sys_wq_entered, K_MSEC(500)),
		   "blocker work failed to start on k_sys_work_q");

	sequence.channels = BIT(0);
	sequence.buffer = &sample;
	sequence.buffer_size = sizeof(sample);
	sequence.resolution = 24;

	zassert_ok(adc_read_async(adc, &sequence, &sig));
	k_msleep(10);
	zassert_ok(gpio_emul_input_set(drdy.port, drdy.pin, 0));

	/* Must complete promptly without waiting for k_sys_work_q. */
	zassert_ok(k_poll(&evt, 1, K_MSEC(200)),
		   "ads1232 async read was starved by blocked k_sys_work_q");
	k_poll_signal_check(&sig, &signaled, &result);
	zassert_equal(signaled, 1U);
	zassert_equal(result, 0);
	zassert_equal(sample, 0x13579b);
	zassert_equal(rising_edges, 25U);

	k_sem_give(&sys_wq_release);
	k_msleep(20);
}

ZTEST(ads1232, test_read_sync_timeout_resets_and_recovers)
{
	struct adc_sequence sequence = { 0 };
	int32_t sample = 0;

	/* Hold DRDY de-asserted (physical HIGH = 1): synchronous adc_read must timeout
	 * after 600 ms and pulse ~PWDN cleanly to recover. */
	zassert_ok(gpio_emul_input_set(drdy.port, drdy.pin, 1));
	pwdn_low_edges = 0U;
	pwdn_high_edges = 0U;

	sequence.channels = BIT(0);
	sequence.buffer = &sample;
	sequence.buffer_size = sizeof(sample);
	sequence.resolution = 24;

	zassert_equal(adc_read(adc, &sequence), -ETIMEDOUT);
	zassert_equal(pwdn_low_edges, 1U, "sync timeout must pulse ~PWDN low");
	zassert_equal(pwdn_high_edges, 1U, "sync timeout must release ~PWDN high");

	rising_edges = 0U;
	sample_bits = 0x2468ACU;
	zassert_ok(gpio_emul_input_set(drdy.port, drdy.pin, 0));
	zassert_ok(adc_read(adc, &sequence));
	zassert_equal(sample, 0x2468AC);
	zassert_equal(rising_edges, 25U);
}

ZTEST_SUITE(ads1232, NULL, ads1232_setup, ads1232_before, NULL, NULL);
