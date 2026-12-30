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

#include <errno.h>
#include <logging/log.h>
#include "plat_util.h"
#include "plat_ioexp.h"
#include "plat_hook.h"
#include "plat_class.h"

LOG_MODULE_REGISTER(plat_ioexp);

/* pca6416a */
typedef struct {
	uint8_t bus;
	uint8_t addr;
	uint8_t output[2]; // OUTPUT_0, OUTPUT_1
	uint8_t config[2]; // CONFIG_0, CONFIG_1
} ioexp_cfg_t;

static const ioexp_cfg_t pca6416a_cfg[PCA6416A_MAX] = {
	[PCA6416A_U641] = { PCA6416A_U641_BUS,
			    PCA6416A_U641_ADDR,
			    { PCA6416A_U641_OUTPUT_0, PCA6416A_U641_OUTPUT_1 },
			    { PCA6416A_U641_CONFIG_0, PCA6416A_U641_CONFIG_1 } },
	[PCA6416A_U753] = { PCA6416A_U753_BUS,
			    PCA6416A_U753_ADDR,
			    { PCA6416A_U753_OUTPUT_0, PCA6416A_U753_OUTPUT_1 },
			    { PCA6416A_U753_CONFIG_0, PCA6416A_U753_CONFIG_1 } },
};

bool pca6416a_i2c_read(uint8_t idx, uint8_t offset, uint8_t *data, uint8_t len)
{
	if (idx >= PCA6416A_MAX)
		return false;

	return plat_i2c_read(pca6416a_cfg[idx].bus, pca6416a_cfg[idx].addr, offset, data, len);
}

bool pca6416a_i2c_write(uint8_t idx, uint8_t offset, uint8_t *data, uint8_t len)
{
	if (idx >= PCA6416A_MAX)
		return false;

	return plat_i2c_write(pca6416a_cfg[idx].bus, pca6416a_cfg[idx].addr, offset, data, len);
}

bool pca6416a_init(uint8_t idx)
{
	if (idx >= PCA6416A_MAX)
		return false;

	uint8_t out[2] = { pca6416a_cfg[idx].output[0], pca6416a_cfg[idx].output[1] };
	uint8_t cfg[2] = { pca6416a_cfg[idx].config[0], pca6416a_cfg[idx].config[1] };

	// write output first so pins switch to the right level when config changes
	if (!pca6416a_i2c_write(idx, PCA6416A_OUTPUT_PORT_0, out, 2))
		return false;
	if (!pca6416a_i2c_write(idx, PCA6416A_CONFIG_0, cfg, 2))
		return false;

	return true;
}

/* pca9554 */
bool pca9554_read(uint8_t bus, uint8_t addr, uint8_t reg, uint8_t *val)
{
	return plat_i2c_read(bus, addr, reg, val, 1);
}

bool pca9554_write(uint8_t bus, uint8_t addr, uint8_t reg, uint8_t val)
{
	return plat_i2c_write(bus, addr, reg, &val, 1);
}

/* EVB IO expanders, powered by DC */
bool evb_ioe_accessible(void)
{
	return (get_asic_board_id() == ASIC_BOARD_ID_EVB) && is_mb_dc_on();
}

// Read-modify-write: only the bits in mask change
static bool ioe_update(uint8_t bus, uint8_t addr, uint8_t offset, uint8_t mask, uint8_t val)
{
	uint8_t data = 0;

	if (!plat_i2c_read(bus, addr, offset, &data, 1))
		return false;

	uint8_t new_data = (data & ~mask) | (val & mask);
	if (new_data == data)
		return true;

	return plat_i2c_write(bus, addr, offset, &new_data, 1);
}

/* tca6424a U200060 */
bool tca6424a_i2c_read(uint8_t offset, uint8_t *data)
{
	return plat_i2c_read(TCA6424A_U200060_BUS, TCA6424A_U200060_ADDR, offset, data, 1);
}

bool tca6424a_update(uint8_t offset, uint8_t mask, uint8_t val)
{
	return ioe_update(TCA6424A_U200060_BUS, TCA6424A_U200060_ADDR, offset, mask, val);
}

/* tcal6416 U200120 */
bool tcal6416_i2c_read(uint8_t offset, uint8_t *data)
{
	return plat_i2c_read(TCAL6416_U200120_BUS, TCAL6416_U200120_ADDR, offset, data, 1);
}

bool tcal6416_update(uint8_t offset, uint8_t mask, uint8_t val)
{
	return ioe_update(TCAL6416_U200120_BUS, TCAL6416_U200120_ADDR, offset, mask, val);
}

/* OSFP P3V3 hot-plug (EVB only), same as sb-el
 * U200053 io0~5 PRE_OSFP_P1~P6 (presence) drive U200051 io0~5 FM_P3V3_P1~P6_EN:
 *   PRE_OSFP high (absent)  -> EN 0
 *   PRE_OSFP low  (present) -> EN 1
 * The IO expanders are only accessible after DC on, so they are set up on the first sync
 * after every DC on.
 */
static bool osfp_p3v3_ioexp_ready = false;

static uint8_t osfp_p3v3_en_from_presence(uint8_t en, uint8_t presence)
{
	return (en & ~OSFP_P3V3_PORT_MASK) | (~presence & OSFP_P3V3_PORT_MASK);
}

bool osfp_p3v3_ioexp_init(void)
{
	if (get_asic_board_id() != ASIC_BOARD_ID_EVB)
		return true;

	// U200053 first: U200051 output depends on its presence input
	// write output first so pins switch to the right level when config changes
	if (!pca9554_write(U200053_IO_BUS, U200053_IO_ADDR, PCA9554_OUTPUT_PORT,
			   U200053_IO_OUTPUT_DEFAULT) ||
	    !pca9554_write(U200053_IO_BUS, U200053_IO_ADDR, PCA9554_CONFIG, U200053_IO_CONFIG)) {
		LOG_ERR("U200053 init fail");
		return false;
	}

	uint8_t presence = 0;
	if (!pca9554_read(U200053_IO_BUS, U200053_IO_ADDR, PCA9554_INPUT_PORT, &presence)) {
		LOG_ERR("Failed to read U200053 presence");
		return false;
	}

	uint8_t en = osfp_p3v3_en_from_presence(U200051_IO_OUTPUT_DEFAULT, presence);
	if (!pca9554_write(U200051_IO_BUS, U200051_IO_ADDR, PCA9554_OUTPUT_PORT, en) ||
	    !pca9554_write(U200051_IO_BUS, U200051_IO_ADDR, PCA9554_CONFIG, U200051_IO_CONFIG)) {
		LOG_ERR("U200051 init fail");
		return false;
	}

	LOG_INF("OSFP P3V3 ioexp init: U200053 presence 0x%02x, U200051 EN 0x%02x", presence, en);
	osfp_p3v3_ioexp_ready = true;
	return true;
}

int osfp_p3v3_en_sync(void)
{
	if (get_asic_board_id() != ASIC_BOARD_ID_EVB)
		return 0;

	// IO expanders lose power at DC off: init again after the next DC on
	if (!is_mb_dc_on()) {
		osfp_p3v3_ioexp_ready = false;
		return 0;
	}

	// first sync after DC on (or init failed): init, it also syncs EN
	if (!osfp_p3v3_ioexp_ready)
		return osfp_p3v3_ioexp_init() ? 0 : -EIO;

	uint8_t presence = 0;
	uint8_t en = 0;
	if (!pca9554_read(U200053_IO_BUS, U200053_IO_ADDR, PCA9554_INPUT_PORT, &presence) ||
	    !pca9554_read(U200051_IO_BUS, U200051_IO_ADDR, PCA9554_OUTPUT_PORT, &en))
		return -EIO;

	uint8_t new_en = osfp_p3v3_en_from_presence(en, presence);
	if (new_en == en)
		return 0;

	if (!pca9554_write(U200051_IO_BUS, U200051_IO_ADDR, PCA9554_OUTPUT_PORT, new_en))
		return -EIO;

	LOG_INF("OSFP P3V3 EN 0x%02x -> 0x%02x (U200053 presence 0x%02x)", en, new_en, presence);
	return 0;
}

/* EVB leak detect
 * U200051 io7 LEAK2_DETECT_ALERT_CPLD_N is the inverse of io6 LEAK2_DETECT:
 *   LEAK2_DETECT high (leak) -> alert 0
 *   LEAK2_DETECT low         -> alert 1
 * U200051 is set up by the OSFP P3V3 sync after DC on, so wait for it.
 */
int evb_leak_detect_sync(void)
{
	if (!is_mb_dc_on() || !osfp_p3v3_ioexp_ready)
		return 0;

	uint8_t in = 0;
	uint8_t out = 0;
	if (!pca9554_read(U200051_IO_BUS, U200051_IO_ADDR, PCA9554_INPUT_PORT, &in) ||
	    !pca9554_read(U200051_IO_BUS, U200051_IO_ADDR, PCA9554_OUTPUT_PORT, &out))
		return -EIO;

	bool leak = (in & U200051_LEAK2_DETECT_BIT) != 0;
	uint8_t new_out =
		leak ? (out & ~U200051_LEAK2_ALERT_N_BIT) : (out | U200051_LEAK2_ALERT_N_BIT);
	if (new_out == out)
		return 0;

	if (!pca9554_write(U200051_IO_BUS, U200051_IO_ADDR, PCA9554_OUTPUT_PORT, new_out))
		return -EIO;

	if (leak)
		LOG_WRN("LEAK2_DETECT asserted, LEAK2_DETECT_ALERT_CPLD_N -> 0");
	else
		LOG_INF("LEAK2_DETECT deasserted, LEAK2_DETECT_ALERT_CPLD_N -> 1");
	return 0;
}

/* other */
void ioexp_init(void)
{
	for (uint8_t i = 0; i < PCA6416A_MAX; i++) {
		// U641 (bootstrap) is powered by DC, it is set up at DC on instead
		if ((i == PCA6416A_U641) && !is_mb_dc_on())
			continue;
		if (!pca6416a_init(i))
			LOG_ERR("pca6416a %d init fail", i);
	}
}
