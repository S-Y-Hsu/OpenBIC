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

#define CLK_GEN_100M_U86_ADDR (0x12 >> 1) // RC210xx, bus3
#define CLK_GEN_U200045_ADDR (0x12 >> 1) // RC210xx, bus2, EVB only
#define CLK_GEN_312_5M_U618_ADDR (0x10 >> 1) // only visible while MMC_U684_OE is high

#define CLK_BUF_100M_U85_ADDR 0x67
#define CLK_BUF_100M_U690_ADDR 0x6C
#define CLK_BUF_100M_U712_ADDR 0x65
#define CLK_BUF_100M_U88_ADDR 0x6F

/* CLK BUF (100MHz) */
#define CLK_BUF_100M_WRITE_LOCK_CLEAR_LOS_EVENT_OFFSET 0x27
#define CLK_BUF_100M_LOS_EVENT_BIT 1
#define CLK_BUF_100M_CLEAR_LOS_EVENT_VALUE 0x02

/* CLK GEN 100MHz (RC210xx) */
#define CLK_GEN_LOSMON_EVENT_OFFSET 0x5A
#define CLK_GEN_LOSMON_EVENT_BIT 1
#define CLK_GEN_CLEAR_LOSMON_EVENT_VALUE 0x02

/* lock status read failure */
#define CLK_LOCK_STATUS_READ_FAIL 0xFF

enum CLOCK_COMPONENT {
	CLK_BUF_100M_U85,
	CLK_BUF_100M_U690,
	CLK_GEN_100M_U86,
	CLK_GEN_312_5M_U618,
	CLK_BUF_100M_U712,
	CLK_BUF_100M_U88,
	CLK_COMPONENT_MAX,
};

enum CLOCK_TYPE {
	CLK_TYPE_BUF_100M,
	CLK_TYPE_GEN_100M,
	CLK_TYPE_GEN_312_5M,
};

enum CLOCK_CLEAR_RESULT {
	CLK_CLEAR_SUCCESS = 0,
	CLK_CLEAR_FAIL = -1,
	CLK_CLEAR_NOT_SUPPORT = -2,
};

typedef struct {
	uint8_t index;
	uint8_t bus;
	uint8_t addr;
	uint8_t type;
	const char *name;
} clock_compnt_mapping;

const clock_compnt_mapping *clock_get_info(uint8_t index);
bool clock_name_get(uint8_t index, const char **name);
bool clock_enum_get(const char *name, uint8_t *index);

uint8_t clk_100mhz_get_lock_status_u86(void);
uint8_t clk_312_5mhz_get_lock_status_u618(void);
uint8_t clk_312_5mhz_get_dpll_lock_status_u618(void);
bool clk_buf_get_los_event(uint8_t index, uint8_t *value);
int clear_clock_status(uint8_t index);

/* PLDM FW update: program the EEPROM behind each clock generator */
uint8_t pldm_pre_clk_update(void *fw_update_param);
uint8_t pldm_clk_update(void *fw_update_param);
uint8_t pldm_post_clk_update(void *fw_update_param);

#endif
