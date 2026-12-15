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

/* PLDM FW update: program the EEPROM behind each clock generator */
uint8_t pldm_pre_clk_update(void *fw_update_param);
uint8_t pldm_clk_update(void *fw_update_param);
uint8_t pldm_post_clk_update(void *fw_update_param);

#endif
