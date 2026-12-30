/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#ifndef PLAT_IOEXP_H
#define PLAT_IOEXP_H

#include <stdint.h>
#include <stdbool.h>
#include <sys/util.h>
#include "plat_i2c.h"

/* pca6416a */
#define PCA6416A_INPUT_PORT_0 0x00
#define PCA6416A_INPUT_PORT_1 0x01
#define PCA6416A_OUTPUT_PORT_0 0x02
#define PCA6416A_OUTPUT_PORT_1 0x03
#define PCA6416A_CONFIG_0 0x06
#define PCA6416A_CONFIG_1 0x07

#define PCA6416A_U641_BUS I2C_BUS1
#define PCA6416A_U641_ADDR 0x20 // 7-bit
#define PCA6416A_U753_BUS I2C_BUS1
#define PCA6416A_U753_ADDR 0x21 // 7-bit

// U641 P0 = OWL_E_BOOT_SOURCE_0~7, P1 = OWL_W_BOOT_SOURCE_0~7, HW default 0
#define PCA6416A_U641_OUTPUT_0 0x00
#define PCA6416A_U641_OUTPUT_1 0x00
#define PCA6416A_U753_OUTPUT_0 0xFF // all input
#define PCA6416A_U753_OUTPUT_1 0xFF

// CONFIG: 1 = input, 0 = output
#define PCA6416A_U641_CONFIG_0 0x00 // all output
#define PCA6416A_U641_CONFIG_1 0x00 // all output
#define PCA6416A_U753_CONFIG_0 0xFF // bit0~6 input, bit7 not used (keep input)
#define PCA6416A_U753_CONFIG_1 0x07 // bit0~2 input, bit3~7 output

enum PCA6416A_IDX {
	PCA6416A_U641 = 0,
	PCA6416A_U753,
	PCA6416A_MAX,
};

/* pca9554 (EVB only) */
enum PCA9554_REG {
	PCA9554_INPUT_PORT = 0,
	PCA9554_OUTPUT_PORT = 1,
	PCA9554_POLARITY_INVERSION = 2,
	PCA9554_CONFIG = 3,
};

#define U200051_IO_BUS I2C_BUS1
#define U200051_IO_ADDR 0x39 // 7-bit
#define U200053_IO_BUS I2C_BUS1
#define U200053_IO_ADDR 0x3B // 7-bit

// U200051 io0~5 = FM_P3V3_P1~P6_EN (output), io6 = LEAK2_DETECT (input),
// io7 = LEAK2_DETECT_ALERT_CPLD_N (output, default 1: no leak)
#define U200051_IO_OUTPUT_DEFAULT 0x80
#define U200051_IO_CONFIG 0x40
// U200053 io0~5 = PRE_OSFP_P1~P6 (input), io6 output default 1, io7 input
#define U200053_IO_OUTPUT_DEFAULT 0x40
#define U200053_IO_CONFIG 0xBF

#define OSFP_P3V3_PORT_MASK GENMASK(5, 0) // io0~5 of U200051 / U200053
#define U200051_LEAK2_DETECT_BIT BIT(6)
#define U200051_LEAK2_ALERT_N_BIT BIT(7)

/* EVB only IO expanders below are powered by DC (accessible after DC on) */

/* tca6424a U200060 */
#define TCA6424A_U200060_BUS I2C_BUS2
#define TCA6424A_U200060_ADDR 0x22 // 7-bit
#define TCA6424A_OUTPUT_PORT_0 0x04
#define TCA6424A_OUTPUT_PORT_1 0x05
#define TCA6424A_OUTPUT_PORT_2 0x06
#define TCA6424A_CONFIG_0 0x0C
// CONFIG register of the same port as an OUTPUT register
#define TCA6424A_CONFIG_OF(output_port) ((output_port) - TCA6424A_OUTPUT_PORT_0 + TCA6424A_CONFIG_0)

/* tcal6416 U200120 */
#define TCAL6416_U200120_BUS I2C_BUS2
#define TCAL6416_U200120_ADDR 0x21 // 7-bit
#define TCAL6416_OUTPUT_PORT_0 0x02
#define TCAL6416_OUTPUT_PORT_1 0x03
#define TCAL6416_CONFIG_0 0x06
// CONFIG register of the same port as an OUTPUT register
#define TCAL6416_CONFIG_OF(output_port) ((output_port) - TCAL6416_OUTPUT_PORT_0 + TCAL6416_CONFIG_0)

// TCA6424A U200060
#define HAMSA_MFIO6_BIT 6 // P1
#define HAMSA_MFIO8_BIT 7 // P1
#define HAMSA_MFIO10_BIT 0 // P2
// TCAL6416 U200120, bit6/7 of both ports are NC (MFIO19)
#define ZORA00_MFIO6_BIT 0 // P0
#define ZORA00_MFIO8_BIT 1 // P0
#define ZORA00_MFIO10_BIT 2 // P0
#define ZORA11_MFIO6_BIT 3 // P0
#define ZORA11_MFIO8_BIT 4 // P0
#define ZORA11_MFIO10_BIT 5 // P0
#define ZORA01_MFIO6_BIT 0 // P1
#define ZORA01_MFIO8_BIT 1 // P1
#define ZORA01_MFIO10_BIT 2 // P1
#define ZORA10_MFIO6_BIT 3 // P1
#define ZORA10_MFIO8_BIT 4 // P1
#define ZORA10_MFIO10_BIT 5 // P1

/* pca6416a */
bool pca6416a_i2c_read(uint8_t idx, uint8_t offset, uint8_t *data, uint8_t len);
bool pca6416a_i2c_write(uint8_t idx, uint8_t offset, uint8_t *data, uint8_t len);
bool pca6416a_init(uint8_t idx);
/* pca9554 */
bool pca9554_read(uint8_t bus, uint8_t addr, uint8_t reg, uint8_t *val);
bool pca9554_write(uint8_t bus, uint8_t addr, uint8_t reg, uint8_t val);
/* EVB IO expanders */
bool evb_ioe_accessible(void);
/* tca6424a */
bool tca6424a_i2c_read(uint8_t offset, uint8_t *data);
bool tca6424a_update(uint8_t offset, uint8_t mask, uint8_t val);
/* tcal6416 */
bool tcal6416_i2c_read(uint8_t offset, uint8_t *data);
bool tcal6416_update(uint8_t offset, uint8_t mask, uint8_t val);
/* OSFP P3V3 hot-plug (EVB only) */
bool osfp_p3v3_ioexp_init(void);
int osfp_p3v3_en_sync(void);
/* EVB leak detect */
int evb_leak_detect_sync(void);
/* other */
void ioexp_init(void);

#endif
