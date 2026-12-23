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

#ifndef PLAT_CLOCK_H
#define PLAT_CLOCK_H

#include <stdint.h>
#include <stdbool.h>

#include "plat_i2c.h"

/* 7-bit address */
#define CLK_BUF_100M_U85_ADDR 0x67
#define CLK_BUF_100M_U690_ADDR 0x6C
#define CLK_BUF_100M_U712_ADDR 0x65
#define CLK_BUF_100M_U88_ADDR 0x6F
#define CLK_GEN_100M_U86_ADDR 0x09
#define CLK_GEN_100M_U200045_ADDR 0x09 // EVB only, visible while EN_MMC_CLKGEN_SW_R is high
#define CLK_GEN_312_5M_U618_ADDR 0x08 // only visible while MMC_U684_OE is high

#define CLK_REG_MAX_LEN 32

enum CLOCK_COMPONENT {
	CLK_BUF_100M_U85,
	CLK_BUF_100M_U690,
	CLK_GEN_100M_U86,
	CLK_GEN_312_5M_U618,
	CLK_BUF_100M_U712,
	CLK_BUF_100M_U88,
	CLK_GEN_100M_U200045,
	CLK_COMPONENT_MAX,
};

/* I2C path switch, see clk_path_select() */
enum CLK_PATH {
	CLK_PATH_NONE, // always on the bus
	CLK_PATH_U86, // EN_MMC_CLKGEN_SW_R
	CLK_PATH_U618, // MMC_U684_OE
};

enum CLOCK_TYPE {
	CLK_TYPE_BUF_100M, // RC190xx, SMBus block access
	CLK_TYPE_GEN_100M, // RC210xx, 1-byte offset, switched to 2-byte offset when needed
	CLK_TYPE_GEN_312_5M, // RC38108, 2-byte offset
};

typedef struct {
	uint8_t index;
	uint8_t bus;
	uint8_t addr;
	uint8_t type;
	uint8_t path; // path to open before accessing the clock itself
	bool evb_only;
	const char *name;
} clock_compnt_mapping;

const clock_compnt_mapping *clock_get_info(uint8_t index);
bool clock_is_supported(uint8_t index);
bool clock_name_get(uint8_t index, const char **name);
bool clock_enum_get(const char *name, uint8_t *index);

/*
 * The functions below open the I2C path to the clock by themselves.
 * Return 0 on success, or
 *   -EINVAL:  invalid argument
 *   -ENOTSUP: not supported by this clock or this board
 *   -EBUSY:   clock EEPROM update is running, or the path is in use
 *   -EIO:     I2C or GPIO failure
 */
int clock_reg_read(uint8_t index, uint16_t offset, uint8_t *data, uint8_t len);
int clock_reg_write(uint8_t index, uint16_t offset, const uint8_t *data, uint8_t len);
int clock_get_apll_lock(uint8_t index, bool *locked); // clock generators
int clock_get_dpll_lock(uint8_t index, bool *locked); // U618 only
int clock_get_los_event(uint8_t index, bool *los); // clock buffers, latched
int clock_clear_los_event(uint8_t index); // clock buffers, -EAGAIN: LOS is still there

/* PLDM FW update: program the EEPROM behind each clock generator */
uint8_t pldm_pre_clk_update(void *fw_update_param);
uint8_t pldm_clk_update(void *fw_update_param);
uint8_t pldm_post_clk_update(void *fw_update_param);

#endif
