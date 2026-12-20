/* Copyright (c) 2026 Jianwei */
/* SPDX-License-Identifier: Apache-2.0 */
#ifndef MODBUS_H
#define MODBUS_H

#include <stdint.h>

#define FALSE 0
#define TRUE 1
#define OFF 0
#define ON 1
#define LIBMODBUS_VERSION_CHECK(maj, min, mic) 1

typedef struct _modbus modbus_t;

modbus_t* modbus_new_rtu(const char* device, int baud, char parity, int data_bit, int stop_bit);
void modbus_free(modbus_t* ctx);
int modbus_set_slave(modbus_t* ctx, int slave);
int modbus_get_slave(modbus_t* ctx);
int modbus_get_response_timeout(modbus_t* ctx, uint32_t* to_sec, uint32_t* to_usec);
int modbus_set_response_timeout(modbus_t* ctx, uint32_t to_sec, uint32_t to_usec);
int modbus_read_input_registers(modbus_t* ctx, int addr, int nb, uint16_t* dest);
int modbus_read_registers(modbus_t* ctx, int addr, int nb, uint16_t* dest);
int modbus_write_register(modbus_t* ctx, int addr, const uint16_t value);
int modbus_write_registers(modbus_t* ctx, int addr, int nb, const uint16_t* src);
const char* modbus_strerror(int errnum);

#endif
