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
#include <string.h>
#include <shell/shell.h>

#include "plat_cpld.h"

/* CPLD 0x39 bit2~0 (MMC_ASIC_JTAG_SEL_2~0) */
enum jtag_mux {
	MUX_HAMSA = 0,
	MUX_ZORA00,
	MUX_ZORA01,
	MUX_OWL_E,
	MUX_OWL_W,
	MUX_ZORA10,
	MUX_ZORA11,
	MUX_JTAG_MUX_MAX,
};

static const char *const jtag_mux_table[MUX_JTAG_MUX_MAX] = {
	[MUX_HAMSA] = "HAMSA",	 [MUX_ZORA00] = "ZORA00", [MUX_ZORA01] = "ZORA01",
	[MUX_OWL_E] = "OWL_E",	 [MUX_OWL_W] = "OWL_W",	  [MUX_ZORA10] = "ZORA10",
	[MUX_ZORA11] = "ZORA11",
};

static int cmd_jtag_mux_set(const struct shell *shell, size_t argc, char **argv)
{
	for (uint8_t i = 0; i < MUX_JTAG_MUX_MAX; i++) {
		if (strcmp(argv[0], jtag_mux_table[i]) != 0)
			continue;

		if (!plat_update_cpld(CPLD_OFFSET_ASIC_JTAG_MUX_SEL, ASIC_JTAG_MUX_SEL_MASK, i)) {
			shell_error(shell, "Failed to set jtag_mux to %s", jtag_mux_table[i]);
			return -1;
		}
		shell_info(shell, "jtag_mux set to %s", jtag_mux_table[i]);
		return 0;
	}

	shell_error(shell, "Unknown target: %s", argv[0]);
	return -1;
}

static int cmd_jtag_mux_get(const struct shell *shell, size_t argc, char **argv)
{
	uint8_t reg = 0;

	if (!plat_read_cpld(CPLD_OFFSET_ASIC_JTAG_MUX_SEL, &reg, 1)) {
		shell_error(shell, "Failed to read jtag_mux");
		return -1;
	}

	uint8_t sel = reg & ASIC_JTAG_MUX_SEL_MASK;
	if (sel >= MUX_JTAG_MUX_MAX) {
		shell_warn(shell, "JTAG MUX : unknown (0x%02x)", sel);
		return 0;
	}

	shell_info(shell, "JTAG MUX : %s", jtag_mux_table[sel]);
	return 0;
}

SHELL_STATIC_SUBCMD_SET_CREATE(jtag_mux_set_cmds, SHELL_CMD(HAMSA, NULL, "HAMSA", cmd_jtag_mux_set),
			       SHELL_CMD(ZORA00, NULL, "ZORA00", cmd_jtag_mux_set),
			       SHELL_CMD(ZORA01, NULL, "ZORA01", cmd_jtag_mux_set),
			       SHELL_CMD(OWL_E, NULL, "OWL_E", cmd_jtag_mux_set),
			       SHELL_CMD(OWL_W, NULL, "OWL_W", cmd_jtag_mux_set),
			       SHELL_CMD(ZORA10, NULL, "ZORA10", cmd_jtag_mux_set),
			       SHELL_CMD(ZORA11, NULL, "ZORA11", cmd_jtag_mux_set),
			       SHELL_SUBCMD_SET_END);

SHELL_STATIC_SUBCMD_SET_CREATE(jtag_mux_sub_cmds,
			       SHELL_CMD(get, NULL, "get jtag_mux status", cmd_jtag_mux_get),
			       SHELL_CMD(set, &jtag_mux_set_cmds, "set jtag_mux target", NULL),
			       SHELL_SUBCMD_SET_END);

SHELL_CMD_REGISTER(jtag_mux, &jtag_mux_sub_cmds, "jtag_mux commands", NULL);
