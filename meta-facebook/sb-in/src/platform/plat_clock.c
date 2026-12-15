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

#include <zephyr.h>
#include <errno.h>
#include <string.h>
#include <logging/log.h>

#include "libutil.h"
#include "pldm_firmware_update.h"
#include "plat_class.h"
#include "plat_clock.h"
#include "plat_gpio.h"
#include "plat_hook.h"
#include "plat_i2c.h"
#include "plat_pldm_fw_update.h"
#include "plat_pldm_sensor.h"
#include "plat_util.h"
#include "plat_work.h"

LOG_MODULE_REGISTER(plat_clock);

#define CLK_I2C_RETRY 3
#define CLK_WAIT_POLLING_END_MS 1000

#define CLK_EEPROM_ADDR 0x50 // both EEPROMs, see clk_path_select()
#define CLK_EEPROM_WRITE_DELAY_MS 6
#define CLK_EEPROM_MAX_PAGE_SIZE 64

enum CLK_PATH {
	CLK_PATH_NONE,
	CLK_PATH_U86,
	CLK_PATH_U618,
};

typedef struct {
	uint8_t comp_id;
	const char *name;
	uint8_t bus;
	enum CLK_PATH path;
	bool evb_only;
	uint32_t eeprom_size;
	uint16_t page_size;
	uint8_t offset_size; // 1: offset bit 10~8 go to the device address (0x50~0x57)
} clk_update_cfg_t;

/* ===== Path switch =====
 * EN_MMC_CLKGEN_SW_R: U86 EEPROM (bus3, M24C16, 0x50~0x57)
 *                     and U200045 EEPROM (bus2, M24C16, 0x50~0x57, EVB only)
 * MMC_U684_OE:        U618 itself (0x08) and its EEPROM (bus3, M24256, 0x50)
 * U86 and U618 EEPROMs answer 0x50 on the same bus, so never open the two paths together.
 */
static int clk_path_select(enum CLK_PATH path)
{
	// close both even if the first one fails
	int ret_u86 = gpio_set(EN_MMC_CLKGEN_SW_R, GPIO_LOW);
	int ret_u618 = gpio_set(MMC_U684_OE, GPIO_LOW);
	int ret = ret_u86 ? ret_u86 : ret_u618;

	if (!ret) {
		if (path == CLK_PATH_U86)
			ret = gpio_set(EN_MMC_CLKGEN_SW_R, GPIO_HIGH);
		else if (path == CLK_PATH_U618)
			ret = gpio_set(MMC_U684_OE, GPIO_HIGH);
	}

	if (ret)
		LOG_ERR("Failed to select clock path %d (%d)", path, ret);

	return ret;
}

/* ===== Update table ===== */
static const clk_update_cfg_t clk_update_table[] = {
	{
		.comp_id = COMPNT_CLK_U618,
		.name = "U618",
		.bus = I2C_BUS3,
		.path = CLK_PATH_U618,
		.eeprom_size = 0x8000, // M24256
		.page_size = 64,
		.offset_size = 2,
	},
	{
		.comp_id = COMPNT_CLK_U86,
		.name = "U86",
		.bus = I2C_BUS3,
		.path = CLK_PATH_U86,
		.eeprom_size = 0x800, // M24C16
		.page_size = 16,
		.offset_size = 1,
	},
	{
		.comp_id = COMPNT_CLK_U200045,
		.name = "U200045",
		.bus = I2C_BUS2,
		.path = CLK_PATH_U86, // same switch as U86
		.evb_only = true,
		.eeprom_size = 0x800, // M24C16
		.page_size = 16,
		.offset_size = 1,
	},
};

static const clk_update_cfg_t *clk_updating; // set by pre-update, cleared by post-update
static bool clk_image_written;

/* ===== EEPROM ===== */
static void clk_eeprom_set_offset(I2C_MSG *msg, const clk_update_cfg_t *cfg, uint32_t offset)
{
	msg->bus = cfg->bus;
	msg->target_addr = CLK_EEPROM_ADDR;

	if (cfg->offset_size == 1) {
		msg->target_addr |= (offset >> 8) & 0x07;
		msg->data[0] = offset & 0xFF;
	} else {
		msg->data[0] = (offset >> 8) & 0xFF;
		msg->data[1] = offset & 0xFF;
	}
}

static int clk_eeprom_read(const clk_update_cfg_t *cfg, uint32_t offset, uint8_t *data, uint8_t len)
{
	I2C_MSG msg = { 0 };

	clk_eeprom_set_offset(&msg, cfg, offset);
	msg.tx_len = cfg->offset_size;
	msg.rx_len = len;

	if (i2c_master_read(&msg, CLK_I2C_RETRY)) {
		LOG_ERR("CLK %s EEPROM read failed, offset 0x%x, len %u", cfg->name, offset, len);
		return -EIO;
	}

	memcpy(data, msg.data, len);
	return 0;
}

/* Must not cross an EEPROM page */
static int clk_eeprom_write_page(const clk_update_cfg_t *cfg, uint32_t offset, const uint8_t *data,
				 uint8_t len)
{
	I2C_MSG msg = { 0 };
	uint8_t read_buf[CLK_EEPROM_MAX_PAGE_SIZE] = { 0 };

	clk_eeprom_set_offset(&msg, cfg, offset);
	msg.tx_len = cfg->offset_size + len;
	memcpy(&msg.data[cfg->offset_size], data, len);

	if (i2c_master_write(&msg, CLK_I2C_RETRY)) {
		LOG_ERR("CLK %s EEPROM write failed, offset 0x%x, len %u", cfg->name, offset, len);
		return -EIO;
	}

	k_msleep(CLK_EEPROM_WRITE_DELAY_MS);

	if (clk_eeprom_read(cfg, offset, read_buf, len))
		return -EIO;

	if (memcmp(read_buf, data, len)) {
		LOG_ERR("CLK %s EEPROM verify failed, offset 0x%x, len %u", cfg->name, offset, len);
		LOG_HEXDUMP_ERR(data, len, "expected");
		LOG_HEXDUMP_ERR(read_buf, len, "read back");
		return -EIO;
	}

	return 0;
}

static void clk_set_polling(bool enable)
{
	set_plat_sensor_polling_enable_flag(enable);
	set_sgpio_fault_scan_enable_flag(enable);
}

/* ===== PLDM FW update ===== */
uint8_t pldm_pre_clk_update(void *fw_update_param)
{
	CHECK_NULL_ARG_WITH_RETURN(fw_update_param, 1);

	pldm_fw_update_param_t *p = (pldm_fw_update_param_t *)fw_update_param;
	const clk_update_cfg_t *cfg = NULL;

	// the framework calls post-update even if pre-update fails
	clk_updating = NULL;
	clk_image_written = false;

	for (size_t i = 0; i < ARRAY_SIZE(clk_update_table); i++) {
		if (clk_update_table[i].comp_id == p->comp_id)
			cfg = &clk_update_table[i];
	}

	if (!cfg) {
		LOG_ERR("Unsupported CLK comp id: 0x%x", p->comp_id);
		return 1;
	}

	if (cfg->evb_only && get_asic_board_id() != ASIC_BOARD_ID_EVB) {
		LOG_ERR("CLK %s only exists on EVB", cfg->name);
		return 1;
	}

	if (!is_mb_dc_on()) {
		LOG_ERR("CLK %s update requires DC on", cfg->name);
		return 1;
	}

	// post-update needs a DC cycle, which has no effect in 1-step mode
	bool step_mode = false;
	if (!is_1step_mode(&step_mode) || step_mode) {
		LOG_ERR("CLK %s update is not allowed in 1-step mode", cfg->name);
		return 1;
	}

	p->bus = cfg->bus;
	p->addr = CLK_EEPROM_ADDR;

	clk_set_polling(false);
	k_msleep(CLK_WAIT_POLLING_END_MS);

	uint8_t probe = 0;
	int ret = clk_path_select(cfg->path);
	if (!ret)
		ret = clk_eeprom_read(cfg, 0, &probe, sizeof(probe));

	if (ret) {
		LOG_ERR("CLK %s prepare update failed (%d)", cfg->name, ret);
		clk_path_select(CLK_PATH_NONE);
		clk_set_polling(true);
		return 1;
	}

	clk_updating = cfg;
	LOG_INF("CLK %s EEPROM update path is ready", cfg->name);
	return 0;
}

uint8_t pldm_clk_update(void *fw_update_param)
{
	CHECK_NULL_ARG_WITH_RETURN(fw_update_param, 1);

	pldm_fw_update_param_t *p = (pldm_fw_update_param_t *)fw_update_param;
	const clk_update_cfg_t *cfg = clk_updating;
	uint32_t image_size = fw_update_cfg.image_size;

	CHECK_NULL_ARG_WITH_RETURN(cfg, 1);
	CHECK_NULL_ARG_WITH_RETURN(p->data, 1);

	if (image_size == 0 || image_size > cfg->eeprom_size) {
		LOG_ERR("CLK %s invalid image size %u, EEPROM size %u", cfg->name, image_size,
			cfg->eeprom_size);
		return 1;
	}

	if (p->data_len == 0 || p->data_ofs >= image_size ||
	    p->data_len > image_size - p->data_ofs) {
		LOG_ERR("CLK %s invalid block, offset 0x%x, len %u, image size %u", cfg->name,
			p->data_ofs, p->data_len, image_size);
		return 1;
	}

	for (uint32_t done = 0; done < p->data_len;) {
		uint32_t offset = p->data_ofs + done;
		uint32_t page_remain = cfg->page_size - offset % cfg->page_size;
		uint32_t len = MIN(p->data_len - done, page_remain);

		if (clk_eeprom_write_page(cfg, offset, p->data + done, len))
			return 1;

		done += len;
	}

	p->next_ofs = p->data_ofs + p->data_len;
	p->next_len = MIN(image_size - p->next_ofs, fw_update_cfg.max_buff_size);
	clk_image_written = (p->next_len == 0);

	return 0;
}

uint8_t pldm_post_clk_update(void *fw_update_param)
{
	ARG_UNUSED(fw_update_param);

	const clk_update_cfg_t *cfg = clk_updating;

	if (!cfg) {
		LOG_ERR("CLK update was not started");
		return 1;
	}
	clk_updating = NULL;

	uint8_t result = 1;

	// the clock generator loads its EEPROM at power on, so the path must be closed by then
	int ret = clk_path_select(CLK_PATH_NONE);
	if (ret) {
		LOG_ERR("CLK %s close path failed (%d), skip DC cycle", cfg->name, ret);
		goto exit;
	}

	if (!clk_image_written) {
		LOG_ERR("CLK %s update did not complete, skip DC cycle", cfg->name);
		goto exit;
	}

	if (!astrid_power_cycle()) {
		LOG_ERR("CLK %s DC cycle failed", cfg->name);
		goto exit;
	}

	// TODO: check APLL lock of U86 / U618 / U200045, reuse the clock code not merged here yet

	LOG_INF("CLK %s EEPROM update completed", cfg->name);
	result = 0;

exit:
	clk_set_polling(true);
	return result;
}
