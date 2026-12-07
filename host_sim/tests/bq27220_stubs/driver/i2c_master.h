#pragma once

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct i2c_master_bus_t *i2c_master_bus_handle_t;
typedef struct i2c_master_dev_t *i2c_master_dev_handle_t;

#define I2C_ADDR_BIT_LEN_7 0

typedef struct {
    int dev_addr_length;
    uint16_t device_address;
    uint32_t scl_speed_hz;
} i2c_device_config_t;

esp_err_t i2c_master_bus_add_device(
    i2c_master_bus_handle_t bus, const i2c_device_config_t *config, i2c_master_dev_handle_t *device
);
esp_err_t i2c_master_bus_rm_device(i2c_master_dev_handle_t device);
esp_err_t i2c_master_transmit(
    i2c_master_dev_handle_t device, const uint8_t *data, size_t length, int timeout_ms
);
esp_err_t i2c_master_transmit_receive(
    i2c_master_dev_handle_t device, const uint8_t *write_data, size_t write_length, uint8_t *read_data,
    size_t read_length, int timeout_ms
);

#ifdef __cplusplus
}
#endif
