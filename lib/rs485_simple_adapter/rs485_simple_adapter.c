/*
 * Copyright (c) 2026 Jianwei
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <errno.h>
#include <string.h>

#include <zephyr/kernel.h>

#include "rs485_simple_adapter/rs485_simple_adapter.h"
#include "reg_store/reg_catalog.h"
#include "reg_store/reg_schema.h"
#include "voltage_control/vc_types.h"

#define RS485_SOF_REQUEST  0xAAU
#define RS485_SOF_RESPONSE 0x55U
#define RS485_NUM_CHANNELS 2U
#define RS485_CMD_TIMEOUT  K_MSEC(200)

/* ---- Pure logic: frame dispatch + startup config (no UART/GPIO, unit-testable) ---- */

/*
 * CFG_TARGET_VOLTAGE / MEASURED_VOLTAGE are raw int16 registers at 0.1 V/LSB
 * (see lib/voltage_control/Kconfig: VC_MAX_TARGET_VOLTAGE, VC_CURRENT_UNIT_EXP
 * help text — "every variant uses a fixed 0.1V/LSB"). Convert to/from whole
 * volts at the wire boundary so the FPGA sees a plain integer.
 */
int16_t rs485_decivolts_to_volts(int16_t raw_decivolts)
{
	return (int16_t)(raw_decivolts >= 0 ? (raw_decivolts + 5) / 10
					    : -((-raw_decivolts + 5) / 10));
}

int16_t rs485_volts_to_decivolts(int16_t volts)
{
	return (int16_t)(volts * 10);
}

int rs485_apply_startup_config(void)
{
	union reg_value mode = { .u16 = VC_OPERATING_MODE_AUTOMATIC };
	union reg_value prot = { .u16 = VC_PROTECTION_MODE_DISABLED };

	if (reg_write(REG_VC_GLOBAL_ID(REG_VC_GLOBAL_FIELD_OPERATING_MODE),
		      mode, RS485_CMD_TIMEOUT) != REG_OK) {
		return -EIO;
	}

	for (uint8_t ch = 0; ch < RS485_NUM_CHANNELS; ch++) {
		if (reg_write(REG_VC_ID(ch, REG_VC_FIELD_CURRENT_PROTECTION_MODE),
			      prot, RS485_CMD_TIMEOUT) != REG_OK) {
			return -EIO;
		}
	}

	return 0;
}

bool rs485_adapter_process_frame(const uint8_t req[RS485_FRAME_LEN],
				 uint8_t resp[RS485_FRAME_LEN])
{
	if (req[0] != RS485_SOF_REQUEST) {
		return false;
	}

	uint8_t reg_sel = req[1];

	if (reg_sel > 5U) {
		return false;
	}

	uint8_t channel;
	union reg_value value;
	enum reg_status status;

	if (reg_sel >= 4U) {
		/* Persist command: REG 4 = persist CH0, REG 5 = persist CH1.
		 * VAL is ignored on the request; the response echoes the
		 * saved target voltage, same shape as a target-voltage write. */
		channel = reg_sel - 4U;

		union reg_value save = { .u16 = VC_PARAM_ACTION_SAVE };

		status = reg_write(REG_VC_ID(channel, REG_VC_FIELD_PARAM_ACTION),
				   save, RS485_CMD_TIMEOUT);
		if (status != REG_OK) {
			return false;
		}
		status = reg_read(REG_VC_ID(channel, REG_VC_FIELD_CFG_TARGET_VOLTAGE), &value);
	} else {
		channel = reg_sel >> 1;
		bool is_write = (reg_sel & 0x01U) == 0U;

		if (is_write) {
			int16_t volts = (int16_t)(req[2] | (req[3] << 8)); /* little-endian */

			value.s16 = rs485_volts_to_decivolts(volts);
			status = reg_write(REG_VC_ID(channel, REG_VC_FIELD_CFG_TARGET_VOLTAGE),
					   value, RS485_CMD_TIMEOUT);
			if (status != REG_OK) {
				return false;
			}
			status = reg_read(REG_VC_ID(channel, REG_VC_FIELD_CFG_TARGET_VOLTAGE), &value);
		} else {
			status = reg_read(REG_VC_ID(channel, REG_VC_FIELD_MEASURED_VOLTAGE), &value);
		}
	}
	if (status != REG_OK) {
		return false;
	}

	int16_t volts_out = rs485_decivolts_to_volts(value.s16);

	resp[0] = RS485_SOF_RESPONSE;
	resp[1] = reg_sel;
	resp[2] = (uint8_t)((uint16_t)volts_out & 0xFFU); /* little-endian */
	resp[3] = (uint8_t)((uint16_t)volts_out >> 8);
	return true;
}

/* ---- UART/GPIO glue (hardware-only, not exercised by native_posix ztest) ---- */

#if defined(CONFIG_UI_RS485_SIMPLE)

#include <zephyr/devicetree.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/uart.h>
#include <zephyr/sys/printk.h>

/*
 * The de-gpios property lives on the existing modbus0 child node under
 * usart6 (see boards/jianwei/jw_hvb/jw_hvb.dts). Devicetree properties are
 * compiled in regardless of CONFIG_MODBUS — only the Modbus driver source
 * is Kconfig-gated — so this reads PG11 with zero DTS changes.
 */
#define RS485_UART_NODE DT_NODELABEL(usart6)
#define RS485_DE_NODE   DT_CHILD(RS485_UART_NODE, modbus0)

static const struct device *const rs485_uart = DEVICE_DT_GET(RS485_UART_NODE);
static const struct gpio_dt_spec rs485_de = GPIO_DT_SPEC_GET(RS485_DE_NODE, de_gpios);

struct rs485_link {
	uint8_t rx_buf[RS485_FRAME_LEN];
	size_t rx_fill;
	uint8_t tx_buf[RS485_FRAME_LEN];
	size_t tx_pos;
};

static struct rs485_link link;

K_MSGQ_DEFINE(rs485_rxq, RS485_FRAME_LEN, 4, 1);
K_THREAD_STACK_DEFINE(rs485_worker_stack, 512);
static struct k_thread rs485_worker_thread;

static void rs485_isr(const struct device *dev, void *user_data)
{
	ARG_UNUSED(user_data);

	if (!uart_irq_update(dev) || !uart_irq_is_pending(dev)) {
		return;
	}

	if (uart_irq_rx_ready(dev)) {
		uint8_t byte;

		while (uart_fifo_read(dev, &byte, 1) == 1) {
			link.rx_buf[link.rx_fill++] = byte;
			if (link.rx_fill == RS485_FRAME_LEN) {
				(void)k_msgq_put(&rs485_rxq, link.rx_buf, K_NO_WAIT);
				link.rx_fill = 0;
			}
		}
	}

	if (uart_irq_tx_ready(dev)) {
		if (link.tx_pos < RS485_FRAME_LEN) {
			link.tx_pos += uart_fifo_fill(dev, &link.tx_buf[link.tx_pos],
						       RS485_FRAME_LEN - link.tx_pos);
		} else if (uart_irq_tx_complete(dev)) {
			uart_irq_tx_disable(dev);
			gpio_pin_set_dt(&rs485_de, 0);
		}
	}
}

static void rs485_begin_tx(const uint8_t frame[RS485_FRAME_LEN])
{
	unsigned int key = irq_lock();

	memcpy(link.tx_buf, frame, RS485_FRAME_LEN);
	link.tx_pos = 0;
	irq_unlock(key);

	gpio_pin_set_dt(&rs485_de, 1);
	uart_irq_tx_enable(rs485_uart);
}

static void rs485_worker_entry(void *p1, void *p2, void *p3)
{
	ARG_UNUSED(p1);
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);

	uint8_t req[RS485_FRAME_LEN];
	uint8_t resp[RS485_FRAME_LEN];

	while (1) {
		k_msgq_get(&rs485_rxq, req, K_FOREVER);
		if (rs485_adapter_process_frame(req, resp)) {
			rs485_begin_tx(resp);
		}
	}
}

static int rs485_uart_start(void)
{
	if (!device_is_ready(rs485_uart) || !gpio_is_ready_dt(&rs485_de)) {
		return -ENODEV;
	}
	if (gpio_pin_configure_dt(&rs485_de, GPIO_OUTPUT_INACTIVE) < 0) {
		return -EIO;
	}

	uart_irq_callback_user_data_set(rs485_uart, rs485_isr, NULL);
	uart_irq_rx_enable(rs485_uart);

	k_thread_create(&rs485_worker_thread, rs485_worker_stack,
			K_THREAD_STACK_SIZEOF(rs485_worker_stack),
			rs485_worker_entry, NULL, NULL, NULL,
			K_PRIO_COOP(7), 0, K_NO_WAIT);

	return 0;
}

int rs485_simple_adapter_init(void)
{
	int ret = rs485_apply_startup_config();

	if (ret < 0) {
		return ret;
	}

	ret = rs485_uart_start();
	if (ret < 0) {
		return ret;
	}

	printk("rs485_simple_adapter: ready (AUTOMATIC, current protection disabled)\n");
	return 0;
}

#endif /* CONFIG_UI_RS485_SIMPLE */
