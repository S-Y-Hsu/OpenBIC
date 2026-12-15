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
#include <shell/shell.h>
#include <stdlib.h>
#include <string.h>
#include "plat_clock.h"

static void print_lock_status(const struct shell *shell, const char *pll, uint8_t status)
{
	if (status == CLK_LOCK_STATUS_READ_FAIL) {
		shell_error(shell, "Failed to get %s lock status", pll);
		return;
	}

	shell_print(shell, "%s lock status, value = %d (%s)", pll, status,
		    status ? "lock" : "unlock");
}

static void clock_status_print_one(const struct shell *shell, uint8_t index)
{
	const clock_compnt_mapping *info = clock_get_info(index);
	if (!info) {
		shell_error(shell, "Invalid clock index: %d", index);
		return;
	}

	switch (info->type) {
	case CLK_TYPE_GEN_100M:
		print_lock_status(shell, "APLL", clk_100mhz_get_lock_status_u86());
		break;
	case CLK_TYPE_GEN_312_5M:
		print_lock_status(shell, "APLL", clk_312_5mhz_get_lock_status_u618());
		print_lock_status(shell, "DPLL", clk_312_5mhz_get_dpll_lock_status_u618());
		break;
	case CLK_TYPE_BUF_100M: {
		uint8_t value = 0;
		if (!clk_buf_get_los_event(index, &value)) {
			shell_error(shell, "Failed to read reg, bus: %d, addr: 0x%x, reg: 0x%x",
				    info->bus, info->addr,
				    CLK_BUF_100M_WRITE_LOCK_CLEAR_LOS_EVENT_OFFSET);
			return;
		}
		shell_print(shell, "WRITE_LOCK_CLEAR_LOS_EVENT Register = 0x%x %s", value,
			    (value == 0) ? "success!" : "fail!");
		break;
	}
	default:
		shell_error(shell, "Unsupported clock type");
		break;
	}
}

static int cmd_clock_status_get(const struct shell *shell, size_t argc, char **argv)
{
	uint8_t index = 0;

	if (!strcmp(argv[1], "all")) {
		for (uint8_t i = 0; i < CLK_COMPONENT_MAX; i++) {
			const char *name = NULL;
			if (!clock_name_get(i, &name))
				continue;
			shell_print(shell, "=== %s ===", name);
			clock_status_print_one(shell, i);
		}
		return 0;
	}

	if (!clock_enum_get(argv[1], &index)) {
		shell_error(shell, "Invalid clock name: %s", argv[1]);
		return -1;
	}

	clock_status_print_one(shell, index);
	return 0;
}

static void clock_status_clear_one(const struct shell *shell, uint8_t index)
{
	const char *name = NULL;
	if (!clock_name_get(index, &name))
		return;

	switch (clear_clock_status(index)) {
	case CLK_CLEAR_SUCCESS:
		shell_print(shell, "clock clear %s success!", name);
		break;
	case CLK_CLEAR_NOT_SUPPORT:
		shell_warn(shell, "clock clear %s not support!", name);
		break;
	default:
		shell_error(shell, "clock clear %s failed!", name);
		break;
	}
}

static int cmd_clock_status_clear(const struct shell *shell, size_t argc, char **argv)
{
	uint8_t index = 0;

	if (!strcmp(argv[1], "all")) {
		for (uint8_t i = 0; i < CLK_COMPONENT_MAX; i++)
			clock_status_clear_one(shell, i);
		return 0;
	}

	if (!clock_enum_get(argv[1], &index)) {
		shell_error(shell, "Invalid clock name: %s", argv[1]);
		return -1;
	}

	clock_status_clear_one(shell, index);
	return 0;
}

static void all_clock_name_get(size_t idx, struct shell_static_entry *entry)
{
	const char *name = NULL;

	if (clock_name_get(idx, &name))
		entry->syntax = name;
	else if (idx == CLK_COMPONENT_MAX)
		entry->syntax = "all";
	else
		entry->syntax = NULL;

	entry->handler = NULL;
	entry->help = NULL;
	entry->subcmd = NULL;
}

SHELL_DYNAMIC_CMD_CREATE(all_clock_name, all_clock_name_get);

SHELL_STATIC_SUBCMD_SET_CREATE(sub_clock_status_cmds,
			       SHELL_CMD_ARG(get, &all_clock_name, "get <clock|all>",
					     cmd_clock_status_get, 2, 0),
			       SHELL_CMD_ARG(clear, &all_clock_name, "clear <clock|all>",
					     cmd_clock_status_clear, 2, 0),
			       SHELL_SUBCMD_SET_END);

SHELL_CMD_REGISTER(clock_status, &sub_clock_status_cmds, "Clock status commands", NULL);
