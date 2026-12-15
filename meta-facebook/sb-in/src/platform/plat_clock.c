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

#include <stdlib.h>
#include <string.h>
#include <zephyr.h>
#include <logging/log.h>
#include "libutil.h"
#include "hal_i2c.h"
#include "plat_i2c.h"
#include "plat_util.h"
#include "plat_clock.h"

LOG_MODULE_REGISTER(plat_clock);

#define CLK_I2C_RETRY 5

static const clock_compnt_mapping clock_compnt_mapping_table[] = {
	{ CLK_BUF_100M_U85, I2C_BUS1, CLK_BUF_100M_U85_ADDR, CLK_TYPE_BUF_100M,
	  "CLK_BUF_100M_U85" },
	{ CLK_BUF_100M_U690, I2C_BUS1, CLK_BUF_100M_U690_ADDR, CLK_TYPE_BUF_100M,
	  "CLK_BUF_100M_U690" },
	{ CLK_GEN_100M_U86, I2C_BUS3, CLK_GEN_100M_U86_ADDR, CLK_TYPE_GEN_100M,
	  "CLK_GEN_100M_U86" },
	{ CLK_GEN_312_5M_U618, I2C_BUS3, CLK_GEN_312_5M_U618_ADDR, CLK_TYPE_GEN_312_5M,
	  "CLK_GEN_312_5M_U618" },
	{ CLK_BUF_100M_U712, I2C_BUS3, CLK_BUF_100M_U712_ADDR, CLK_TYPE_BUF_100M,
	  "CLK_BUF_100M_U712" },
	{ CLK_BUF_100M_U88, I2C_BUS3, CLK_BUF_100M_U88_ADDR, CLK_TYPE_BUF_100M,
	  "CLK_BUF_100M_U88" },
};

BUILD_ASSERT(ARRAY_SIZE(clock_compnt_mapping_table) == CLK_COMPONENT_MAX,
	     "clock_compnt_mapping_table size mismatch");

const clock_compnt_mapping *clock_get_info(uint8_t index)
{
	if (index >= CLK_COMPONENT_MAX)
		return NULL;

	return &clock_compnt_mapping_table[index];
}

bool clock_name_get(uint8_t index, const char **name)
{
	CHECK_NULL_ARG_WITH_RETURN(name, false);

	const clock_compnt_mapping *info = clock_get_info(index);
	if (!info) {
		*name = NULL;
		return false;
	}

	*name = info->name;
	return true;
}

bool clock_enum_get(const char *name, uint8_t *index)
{
	CHECK_NULL_ARG_WITH_RETURN(name, false);
	CHECK_NULL_ARG_WITH_RETURN(index, false);

	for (uint8_t i = 0; i < CLK_COMPONENT_MAX; i++) {
		if (!strcmp(name, clock_compnt_mapping_table[i].name)) {
			*index = i;
			return true;
		}
	}

	return false;
}

/* Read a register with a 2-byte offset (HSB first) */
static bool clk_read_2byte_offset(uint8_t bus, uint8_t addr, uint16_t offset, uint8_t *data)
{
	I2C_MSG i2c_msg = { 0 };
	i2c_msg.bus = bus;
	i2c_msg.target_addr = addr;
	i2c_msg.tx_len = 2;
	i2c_msg.rx_len = 1;
	i2c_msg.data[0] = (offset >> 8) & 0xFF;
	i2c_msg.data[1] = offset & 0xFF;

	if (i2c_master_read_without_error_log(&i2c_msg, CLK_I2C_RETRY))
		return false;

	*data = i2c_msg.data[0];
	return true;
}

uint8_t clk_100mhz_get_lock_status_u86(void)
{
/* RC210xx: switch to 2-byte address mode to access APLL status */
#define SSI_GLOBAL_CNFG_REG 0x26
#define SET_TWO_BYTE_ADDRESS 0x05
#define SET_ONE_BYTE_ADDRESS 0x01
#define U86_APLL_STS_REG 0x013F
	uint8_t bus = I2C_BUS3;
	uint8_t addr = CLK_GEN_100M_U86_ADDR;
	uint8_t write_data = SET_TWO_BYTE_ADDRESS;
	uint8_t sts = 0;
	bool read_ok;

	if (!plat_i2c_write(bus, addr, SSI_GLOBAL_CNFG_REG, &write_data, 1)) {
		LOG_ERR("Failed to set clock 0x%02x to 2-byte address mode", addr);
		return CLK_LOCK_STATUS_READ_FAIL;
	}

	read_ok = clk_read_2byte_offset(bus, addr, U86_APLL_STS_REG, &sts);
	if (!read_ok)
		LOG_ERR("Failed to read clock 0x%02x APLL lock status", addr);

	/* Always switch back to 1-byte address mode */
	write_data = SET_ONE_BYTE_ADDRESS;
	if (!plat_i2c_write(bus, addr, SSI_GLOBAL_CNFG_REG, &write_data, 1)) {
		LOG_ERR("Failed to set clock 0x%02x to 1-byte address mode", addr);
		return CLK_LOCK_STATUS_READ_FAIL;
	}

	if (!read_ok)
		return CLK_LOCK_STATUS_READ_FAIL;

	return sts & BIT(0); // bit0: APLL lock status
}

uint8_t clk_312_5mhz_get_lock_status_u618(void)
{
#define U618_APLL_STS_REG 0x00BD
	uint8_t sts = 0;

	if (!clk_read_2byte_offset(I2C_BUS3, CLK_GEN_312_5M_U618_ADDR, U618_APLL_STS_REG, &sts)) {
		LOG_ERR("Failed to read 312.5MHz clock(U618) APLL lock status");
		return CLK_LOCK_STATUS_READ_FAIL;
	}

	return sts & BIT(0); // bit0: APLL lock status
}

uint8_t clk_312_5mhz_get_dpll_lock_status_u618(void)
{
#define U618_DPLL0_STS_REG 0x0580
	uint8_t sts = 0;

	if (!clk_read_2byte_offset(I2C_BUS3, CLK_GEN_312_5M_U618_ADDR, U618_DPLL0_STS_REG, &sts)) {
		LOG_ERR("Failed to read 312.5MHz clock(U618) DPLL lock status");
		return CLK_LOCK_STATUS_READ_FAIL;
	}

	return sts & BIT(0); // bit0: DPLL0 lock status
}

/* SMBus block read: data[0] is byte count, data[1] is register value */
static bool clk_block_read_byte(uint8_t bus, uint8_t addr, uint8_t offset, uint8_t *value)
{
	I2C_MSG i2c_msg = { 0 };
	i2c_msg.bus = bus;
	i2c_msg.target_addr = addr;
	i2c_msg.tx_len = 1;
	i2c_msg.rx_len = 2;
	i2c_msg.data[0] = offset;

	if (i2c_master_read(&i2c_msg, CLK_I2C_RETRY))
		return false;

	*value = i2c_msg.data[1];
	return true;
}

/* SMBus block write with 1 byte data */
static bool clk_block_write_byte(uint8_t bus, uint8_t addr, uint8_t offset, uint8_t value)
{
	I2C_MSG i2c_msg = { 0 };
	i2c_msg.bus = bus;
	i2c_msg.target_addr = addr;
	i2c_msg.tx_len = 3;
	i2c_msg.rx_len = 0;
	i2c_msg.data[0] = offset;
	i2c_msg.data[1] = 1; // byte count
	i2c_msg.data[2] = value;

	if (i2c_master_write(&i2c_msg, CLK_I2C_RETRY))
		return false;

	return true;
}

bool clk_buf_get_los_event(uint8_t index, uint8_t *value)
{
	CHECK_NULL_ARG_WITH_RETURN(value, false);

	const clock_compnt_mapping *info = clock_get_info(index);
	if (!info || info->type != CLK_TYPE_BUF_100M)
		return false;

	if (!clk_block_read_byte(info->bus, info->addr,
				 CLK_BUF_100M_WRITE_LOCK_CLEAR_LOS_EVENT_OFFSET, value)) {
		LOG_ERR("Failed to read %s LOS event, bus: %d, addr: 0x%x, reg: 0x%x", info->name,
			info->bus, info->addr, CLK_BUF_100M_WRITE_LOCK_CLEAR_LOS_EVENT_OFFSET);
		return false;
	}

	return true;
}

/* Read the event register, write-1-to-clear only if the event bit is set */
static int clk_clear_event(const clock_compnt_mapping *info, uint8_t offset, uint8_t event_bit,
			   uint8_t clear_value)
{
	uint8_t value = 0;

	if (!clk_block_read_byte(info->bus, info->addr, offset, &value)) {
		LOG_ERR("Failed to read %s event, bus: %d, addr: 0x%x, reg: 0x%x", info->name,
			info->bus, info->addr, offset);
		return CLK_CLEAR_FAIL;
	}

	if (!(value & BIT(event_bit)))
		return CLK_CLEAR_SUCCESS;

	if (!clk_block_write_byte(info->bus, info->addr, offset, clear_value)) {
		LOG_ERR("Failed to clear %s event, bus: %d, addr: 0x%x, reg: 0x%x", info->name,
			info->bus, info->addr, offset);
		return CLK_CLEAR_FAIL;
	}

	return CLK_CLEAR_SUCCESS;
}

int clear_clock_status(uint8_t index)
{
	const clock_compnt_mapping *info = clock_get_info(index);
	if (!info)
		return CLK_CLEAR_FAIL;

	switch (info->type) {
	case CLK_TYPE_BUF_100M:
		return clk_clear_event(info, CLK_BUF_100M_WRITE_LOCK_CLEAR_LOS_EVENT_OFFSET,
				       CLK_BUF_100M_LOS_EVENT_BIT,
				       CLK_BUF_100M_CLEAR_LOS_EVENT_VALUE);
	case CLK_TYPE_GEN_100M:
		return clk_clear_event(info, CLK_GEN_LOSMON_EVENT_OFFSET, CLK_GEN_LOSMON_EVENT_BIT,
				       CLK_GEN_CLEAR_LOSMON_EVENT_VALUE);
	case CLK_TYPE_GEN_312_5M:
	default:
		return CLK_CLEAR_NOT_SUPPORT;
	}
}
