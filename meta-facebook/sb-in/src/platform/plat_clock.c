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
#include <sys/byteorder.h>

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
#define CLK_LOCK_TIMEOUT_MS 1000
#define CLK_PLL_LOCK_TIMEOUT_MS 2000 // after DC on; RC38108 start-up time is 31 ms max
#define CLK_PLL_LOCK_POLL_MS 100

#define CLK_EEPROM_ADDR 0x50 // both EEPROMs, see clk_path_select()
#define CLK_EEPROM_WRITE_DELAY_MS 6
#define CLK_EEPROM_MAX_PAGE_SIZE 64

typedef struct {
	uint8_t comp_id;
	uint8_t clk_index; // enum CLOCK_COMPONENT, for the PLL lock check after update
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
 *                     and U200045 itself (bus2, 0x09) and its EEPROM (bus2, M24C16, 0x50~0x57),
 *                     U200045 is EVB only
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
		.clk_index = CLK_GEN_312_5M_U618,
		.name = "U618",
		.bus = I2C_BUS3,
		.path = CLK_PATH_U618,
		.eeprom_size = 0x8000, // M24256
		.page_size = 64,
		.offset_size = 2,
	},
	{
		.comp_id = COMPNT_CLK_U86,
		.clk_index = CLK_GEN_100M_U86,
		.name = "U86",
		.bus = I2C_BUS3,
		.path = CLK_PATH_U86,
		.eeprom_size = 0x800, // M24C16
		.page_size = 16,
		.offset_size = 1,
	},
	{
		.comp_id = COMPNT_CLK_U200045,
		.clk_index = CLK_GEN_100M_U200045,
		.name = "U200045",
		.bus = I2C_BUS2,
		.path = CLK_PATH_U86, // same switch as U86
		.evb_only = true,
		.eeprom_size = 0x800, // M24C16
		.page_size = 16,
		.offset_size = 1,
	},
};

/* clk_mutex protects the path switch, clk_updating and the U86/U200045 offset size.
 * An update spans several PLDM commands, so clk_updating keeps the path reserved in between.
 */
K_MUTEX_DEFINE(clk_mutex);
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

static int clk_update_reserve(const clk_update_cfg_t *cfg)
{
	if (k_mutex_lock(&clk_mutex, K_MSEC(CLK_LOCK_TIMEOUT_MS)))
		return -EBUSY;

	clk_updating = cfg;
	k_mutex_unlock(&clk_mutex);
	return 0;
}

static void clk_update_release(void)
{
	k_mutex_lock(&clk_mutex, K_FOREVER);
	clk_updating = NULL;
	k_mutex_unlock(&clk_mutex);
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

	if (clk_update_reserve(cfg)) {
		LOG_ERR("CLK %s path is in use", cfg->name);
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
		clk_update_release();
		clk_set_polling(true);
		return 1;
	}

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

static bool clk_wait_pll_locked(const clk_update_cfg_t *cfg)
{
	const clock_compnt_mapping *info = clock_get_info(cfg->clk_index);
	bool check_dpll = (info->type == CLK_TYPE_GEN_312_5M);
	bool apll = false;
	bool dpll = false;
	int apll_ret = 0;
	int dpll_ret = 0;

	for (int waited = 0;; waited += CLK_PLL_LOCK_POLL_MS) {
		apll_ret = clock_get_apll_lock(cfg->clk_index, &apll);
		if (check_dpll)
			dpll_ret = clock_get_dpll_lock(cfg->clk_index, &dpll);

		if (!apll_ret && apll && (!check_dpll || (!dpll_ret && dpll)))
			return true;

		if (waited >= CLK_PLL_LOCK_TIMEOUT_MS)
			break;
		k_msleep(CLK_PLL_LOCK_POLL_MS);
	}

	if (check_dpll)
		LOG_ERR("CLK %s not locked after update: APLL %d (ret %d), DPLL %d (ret %d)",
			cfg->name, apll, apll_ret, dpll, dpll_ret);
	else
		LOG_ERR("CLK %s not locked after update: APLL %d (ret %d)", cfg->name, apll,
			apll_ret);
	return false;
}

uint8_t pldm_post_clk_update(void *fw_update_param)
{
	ARG_UNUSED(fw_update_param);

	const clk_update_cfg_t *cfg = clk_updating;

	if (!cfg) {
		LOG_ERR("CLK update was not started");
		return 1;
	}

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

	result = 0;

exit:
	clk_update_release();

	// lock check uses the normal clock access, so do it after release
	if (!result) {
		if (clk_wait_pll_locked(cfg))
			LOG_INF("CLK %s EEPROM update completed", cfg->name);
		else
			result = 1;
	}

	clk_set_polling(true);
	return result;
}

/* ===== Clock access ===== */
/* RC190xx (U85/U690/U712/U88) */
#define RC190XX_LOS_EVENT_REG 0x27
#define RC190XX_LOS_EVENT_BIT 1 // write 1 to clear; bit0 toggles the write lock, keep it 0

/* RC210xx (U86/U200045) */
#define RC210XX_SSI_GLOBAL_CNFG_REG 0x26
#define RC210XX_ONE_BYTE_OFFSET 0x01
#define RC210XX_TWO_BYTE_OFFSET 0x05
#define RC210XX_APLL_STS_REG 0x013F

/* RC38108 (U618) */
#define RC38108_APLL_STS_REG 0x00BD
#define RC38108_DPLL0_STS_REG 0x0580

#define CLK_LOCK_STS_BIT 0 // same bit in all the lock status registers above

static const clock_compnt_mapping clock_compnt_mapping_table[] = {
	{ CLK_BUF_100M_U85, I2C_BUS1, CLK_BUF_100M_U85_ADDR, CLK_TYPE_BUF_100M, CLK_PATH_NONE,
	  false, "CLK_BUF_100M_U85" },
	{ CLK_BUF_100M_U690, I2C_BUS1, CLK_BUF_100M_U690_ADDR, CLK_TYPE_BUF_100M, CLK_PATH_NONE,
	  false, "CLK_BUF_100M_U690" },
	{ CLK_GEN_100M_U86, I2C_BUS3, CLK_GEN_100M_U86_ADDR, CLK_TYPE_GEN_100M, CLK_PATH_NONE,
	  false, "CLK_GEN_100M_U86" },
	{ CLK_GEN_312_5M_U618, I2C_BUS3, CLK_GEN_312_5M_U618_ADDR, CLK_TYPE_GEN_312_5M,
	  CLK_PATH_U618, false, "CLK_GEN_312_5M_U618" },
	{ CLK_BUF_100M_U712, I2C_BUS3, CLK_BUF_100M_U712_ADDR, CLK_TYPE_BUF_100M, CLK_PATH_NONE,
	  false, "CLK_BUF_100M_U712" },
	{ CLK_BUF_100M_U88, I2C_BUS3, CLK_BUF_100M_U88_ADDR, CLK_TYPE_BUF_100M, CLK_PATH_NONE,
	  false, "CLK_BUF_100M_U88" },
	{ CLK_GEN_100M_U200045, I2C_BUS2, CLK_GEN_100M_U200045_ADDR, CLK_TYPE_GEN_100M,
	  CLK_PATH_U86, true, "CLK_GEN_100M_U200045" },
};

BUILD_ASSERT(ARRAY_SIZE(clock_compnt_mapping_table) == CLK_COMPONENT_MAX,
	     "clock_compnt_mapping_table size mismatch");

const clock_compnt_mapping *clock_get_info(uint8_t index)
{
	if (index >= CLK_COMPONENT_MAX)
		return NULL;

	return &clock_compnt_mapping_table[index];
}

bool clock_is_supported(uint8_t index)
{
	const clock_compnt_mapping *info = clock_get_info(index);

	return info && (!info->evb_only || get_asic_board_id() == ASIC_BOARD_ID_EVB);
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

/* Lock the clock access and open the path if the clock is behind a switch */
static int clk_access_begin(const clock_compnt_mapping *info)
{
	if (k_mutex_lock(&clk_mutex, K_MSEC(CLK_LOCK_TIMEOUT_MS)))
		return -EBUSY;

	int ret = 0;
	if (clk_updating)
		ret = -EBUSY;
	else if (info->path != CLK_PATH_NONE && clk_path_select(info->path))
		ret = -EIO;

	if (ret == -EIO)
		clk_path_select(CLK_PATH_NONE);
	if (ret)
		k_mutex_unlock(&clk_mutex);

	return ret;
}

/* Return the access result, or -EIO if the path can not be closed */
static int clk_access_end(const clock_compnt_mapping *info, int ret)
{
	if (info->path != CLK_PATH_NONE && clk_path_select(CLK_PATH_NONE))
		ret = -EIO;

	k_mutex_unlock(&clk_mutex);
	return ret;
}

static int clk_i2c_read(const clock_compnt_mapping *info, uint16_t offset, uint8_t offset_size,
			uint8_t *data, uint8_t len)
{
	I2C_MSG msg = { 0 };
	msg.bus = info->bus;
	msg.target_addr = info->addr;
	msg.tx_len = offset_size;
	msg.rx_len = len;

	if (offset_size == 2)
		sys_put_be16(offset, msg.data);
	else
		msg.data[0] = offset;

	if (i2c_master_read(&msg, CLK_I2C_RETRY)) {
		LOG_ERR("%s read failed, offset 0x%04x, len %u", info->name, offset, len);
		return -EIO;
	}

	memcpy(data, msg.data, len);
	return 0;
}

static int clk_i2c_write(const clock_compnt_mapping *info, uint16_t offset, uint8_t offset_size,
			 const uint8_t *data, uint8_t len)
{
	I2C_MSG msg = { 0 };
	msg.bus = info->bus;
	msg.target_addr = info->addr;
	msg.tx_len = offset_size + len;

	if (offset_size == 2)
		sys_put_be16(offset, msg.data);
	else
		msg.data[0] = offset;
	memcpy(&msg.data[offset_size], data, len);

	if (i2c_master_write(&msg, CLK_I2C_RETRY)) {
		LOG_ERR("%s write failed, offset 0x%04x, len %u", info->name, offset, len);
		return -EIO;
	}

	return 0;
}

static int rc210xx_set_offset_size(const clock_compnt_mapping *info, uint8_t old_size,
				   uint8_t new_size)
{
	uint8_t value = (new_size == 2) ? RC210XX_TWO_BYTE_OFFSET : RC210XX_ONE_BYTE_OFFSET;

	return clk_i2c_write(info, RC210XX_SSI_GLOBAL_CNFG_REG, old_size, &value, 1);
}

/* Caller holds clk_mutex. write_data is NULL for a read. */
static int clk_reg_xfer(const clock_compnt_mapping *info, uint16_t offset, uint8_t *read_data,
			const uint8_t *write_data, uint8_t len)
{
	uint8_t buf[CLK_REG_MAX_LEN + 1] = { 0 };
	int ret = 0;

	switch (info->type) {
	case CLK_TYPE_BUF_100M:
		// SMBus block access, the first byte is the byte count
		if (write_data) {
			buf[0] = len;
			memcpy(&buf[1], write_data, len);
			return clk_i2c_write(info, offset, 1, buf, len + 1);
		}

		ret = clk_i2c_read(info, offset, 1, buf, len + 1);
		if (ret)
			return ret;
		if (buf[0] < len) {
			LOG_ERR("%s only returns %u bytes in one read", info->name, buf[0]);
			return -EINVAL;
		}
		memcpy(read_data, &buf[1], len);
		return 0;

	case CLK_TYPE_GEN_100M: {
		if (offset <= UINT8_MAX)
			return write_data ? clk_i2c_write(info, offset, 1, write_data, len) :
					    clk_i2c_read(info, offset, 1, read_data, len);

		ret = rc210xx_set_offset_size(info, 1, 2);
		if (ret)
			return ret;

		ret = write_data ? clk_i2c_write(info, offset, 2, write_data, len) :
				   clk_i2c_read(info, offset, 2, read_data, len);

		// always switch back, even if the access failed
		int restore_ret = rc210xx_set_offset_size(info, 2, 1);
		return ret ? ret : restore_ret;
	}

	case CLK_TYPE_GEN_312_5M:
		return write_data ? clk_i2c_write(info, offset, 2, write_data, len) :
				    clk_i2c_read(info, offset, 2, read_data, len);

	default:
		return -ENOTSUP;
	}
}

static int clk_reg_access(uint8_t index, uint16_t offset, uint8_t *read_data,
			  const uint8_t *write_data, uint8_t len)
{
	const clock_compnt_mapping *info = clock_get_info(index);

	if (!info || len == 0 || len > CLK_REG_MAX_LEN)
		return -EINVAL;
	if (info->type == CLK_TYPE_BUF_100M && offset > UINT8_MAX)
		return -EINVAL;
	if (!clock_is_supported(index))
		return -ENOTSUP;

	int ret = clk_access_begin(info);
	if (ret)
		return ret;

	ret = clk_reg_xfer(info, offset, read_data, write_data, len);
	return clk_access_end(info, ret);
}

int clock_reg_read(uint8_t index, uint16_t offset, uint8_t *data, uint8_t len)
{
	CHECK_NULL_ARG_WITH_RETURN(data, -EINVAL);

	return clk_reg_access(index, offset, data, NULL, len);
}

int clock_reg_write(uint8_t index, uint16_t offset, const uint8_t *data, uint8_t len)
{
	CHECK_NULL_ARG_WITH_RETURN(data, -EINVAL);

	return clk_reg_access(index, offset, NULL, data, len);
}

/* ===== Clock status ===== */
static int clk_read_bit(uint8_t index, uint16_t offset, uint8_t bit, bool *value)
{
	uint8_t data = 0;
	int ret = clock_reg_read(index, offset, &data, 1);

	if (!ret)
		*value = data & BIT(bit);

	return ret;
}

int clock_get_apll_lock(uint8_t index, bool *locked)
{
	CHECK_NULL_ARG_WITH_RETURN(locked, -EINVAL);

	const clock_compnt_mapping *info = clock_get_info(index);
	if (!info)
		return -EINVAL;

	switch (info->type) {
	case CLK_TYPE_GEN_100M:
		return clk_read_bit(index, RC210XX_APLL_STS_REG, CLK_LOCK_STS_BIT, locked);
	case CLK_TYPE_GEN_312_5M:
		return clk_read_bit(index, RC38108_APLL_STS_REG, CLK_LOCK_STS_BIT, locked);
	default:
		return -ENOTSUP;
	}
}

int clock_get_dpll_lock(uint8_t index, bool *locked)
{
	CHECK_NULL_ARG_WITH_RETURN(locked, -EINVAL);

	const clock_compnt_mapping *info = clock_get_info(index);
	if (!info)
		return -EINVAL;
	if (info->type != CLK_TYPE_GEN_312_5M)
		return -ENOTSUP;

	return clk_read_bit(index, RC38108_DPLL0_STS_REG, CLK_LOCK_STS_BIT, locked);
}

int clock_get_los_event(uint8_t index, bool *los)
{
	CHECK_NULL_ARG_WITH_RETURN(los, -EINVAL);

	const clock_compnt_mapping *info = clock_get_info(index);
	if (!info)
		return -EINVAL;
	if (info->type != CLK_TYPE_BUF_100M)
		return -ENOTSUP;

	return clk_read_bit(index, RC190XX_LOS_EVENT_REG, RC190XX_LOS_EVENT_BIT, los);
}

int clock_clear_los_event(uint8_t index)
{
	const uint8_t clear = BIT(RC190XX_LOS_EVENT_BIT);
	bool los = false;

	int ret = clock_get_los_event(index, &los);
	if (ret || !los)
		return ret;

	ret = clock_reg_write(index, RC190XX_LOS_EVENT_REG, &clear, 1);
	if (ret)
		return ret;

	ret = clock_get_los_event(index, &los);
	if (ret)
		return ret;

	return los ? -EAGAIN : 0;
}
