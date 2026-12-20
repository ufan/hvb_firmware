/* Copyright (c) 2026 Jianwei */
/* SPDX-License-Identifier: Apache-2.0 */
#include "mock_modbus.h"
#include <stdlib.h>
#include <string.h>

struct _modbus {
    int slave;
    uint32_t sec;
    uint32_t usec;
};

modbus_t* modbus_new_rtu(const char* device, int baud, char parity, int data_bit, int stop_bit) {
    (void)device; (void)baud; (void)parity; (void)data_bit; (void)stop_bit;
    modbus_t* ctx = (modbus_t*)calloc(1, sizeof(modbus_t));
    if (ctx) {
        ctx->slave = 1;
        ctx->sec = 0;
        ctx->usec = 500000;
    }
    return ctx;
}
void modbus_free(modbus_t* ctx) { free(ctx); }
int modbus_set_slave(modbus_t* ctx, int slave) { if (!ctx) return -1; ctx->slave = slave; return 0; }
int modbus_get_slave(modbus_t* ctx) { return ctx ? ctx->slave : -1; }
int modbus_get_response_timeout(modbus_t* ctx, uint32_t* s, uint32_t* u) {
    if (!ctx || !s || !u) return -1;
    *s = ctx->sec; *u = ctx->usec; return 0;
}
int modbus_set_response_timeout(modbus_t* ctx, uint32_t s, uint32_t u) {
    if (!ctx) return -1;
    ctx->sec = s; ctx->usec = u; return 0;
}
int modbus_read_input_registers(modbus_t* ctx, int addr, int nb, uint16_t* dest) {
    (void)ctx; (void)addr;
    if (dest && nb > 0) memset(dest, 0, (size_t)nb * sizeof(uint16_t));
    return nb;
}
int modbus_read_registers(modbus_t* ctx, int addr, int nb, uint16_t* dest) {
    (void)ctx; (void)addr;
    if (dest && nb > 0) memset(dest, 0, (size_t)nb * sizeof(uint16_t));
    return nb;
}
int modbus_write_register(modbus_t* ctx, int addr, const uint16_t value) {
    (void)ctx; (void)addr; (void)value; return 1;
}
int modbus_write_registers(modbus_t* ctx, int addr, int nb, const uint16_t* src) {
    (void)ctx; (void)addr; (void)src; return nb;
}
const char* modbus_strerror(int errnum) { return strerror(errnum); }
