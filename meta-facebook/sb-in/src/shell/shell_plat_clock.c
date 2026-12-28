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
#include <shell/shell.h>
#include <stdlib.h>
#include <string.h>

#include "plat_clock.h"
#include "shell_plat_clock.h"

#define CLOCK_SET_MAX_VALUES 4

static void print_clock_error(const struct shell *shell, const char *name, const char *action,
			      int ret)
{
	switch (ret) {
	case -EBUSY:
		shell_error(shell, "%s %s failed: busy, clock update is running", name, action);
		break;
	case -ENOTSUP:
		shell_warn(shell, "%s %s is not supported", name, action);
		break;
	case -EINVAL:
		shell_error(shell, "%s %s failed: invalid argument (offset/length out of range)",
			    name, action);
		break;
	case -EAGAIN:
		shell_error(shell, "%s %s failed: clock input is still lost", name, action);
		break;
	default:
		shell_error(shell, "%s %s failed (%d)", name, action, ret);
		break;
	}
}

/* Get the clock index from its name, and check it exists on this board */
static bool parse_clock(const struct shell *shell, const char *name, uint8_t *index)
{
	if (!clock_enum_get(name, index)) {
		shell_error(shell, "Invalid clock name: %s", name);
		return false;
	}

	if (!clock_is_supported(*index)) {
		shell_warn(shell, "%s is only supported on EVB", name);
		return false;
	}

	return true;
}

static bool parse_number(const struct shell *shell, const char *str, int base, unsigned long max,
			 unsigned long *value)
{
	char *end = NULL;

	*value = strtoul(str, &end, base);
	if (end == str || *end != '\0' || *value > max) {
		shell_error(shell, "Invalid value: %s", str);
		return false;
	}

	return true;
}

/* ===== clock get/set ===== */
static int cmd_clock_get(const struct shell *shell, size_t argc, char **argv)
{
	uint8_t index = 0;
	unsigned long offset = 0;
	unsigned long len = 0;
	uint8_t data[CLK_REG_MAX_LEN] = { 0 };

	if (!parse_clock(shell, argv[1], &index) ||
	    !parse_number(shell, argv[2], 16, UINT16_MAX, &offset) ||
	    !parse_number(shell, argv[3], 10, CLK_REG_MAX_LEN, &len))
		return -EINVAL;

	int ret = clock_reg_read(index, offset, data, len);
	if (ret) {
		print_clock_error(shell, argv[1], "get", ret);
		return ret;
	}

	for (size_t i = 0; i < len; i++)
		shell_print(shell, "0x%04x = 0x%02x", (unsigned int)(offset + i), data[i]);

	return 0;
}

static int cmd_clock_set(const struct shell *shell, size_t argc, char **argv)
{
	uint8_t index = 0;
	unsigned long offset = 0;
	uint8_t data[CLOCK_SET_MAX_VALUES] = { 0 };
	size_t len = argc - 3;

	if (!parse_clock(shell, argv[1], &index) ||
	    !parse_number(shell, argv[2], 16, UINT16_MAX, &offset))
		return -EINVAL;

	for (size_t i = 0; i < len; i++) {
		unsigned long value = 0;
		if (!parse_number(shell, argv[3 + i], 16, UINT8_MAX, &value))
			return -EINVAL;
		data[i] = value;
	}

	int ret = clock_reg_write(index, offset, data, len);
	if (ret) {
		print_clock_error(shell, argv[1], "set", ret);
		return ret;
	}

	shell_print(shell, "%s set 0x%04x success", argv[1], (unsigned int)offset);
	return 0;
}

/* ===== clock_status get/clear ===== */
static int print_lock_status(const struct shell *shell, const char *name, const char *pll,
			     int (*get_lock)(uint8_t index, bool *locked), uint8_t index)
{
	bool locked = false;
	int ret = get_lock(index, &locked);

	if (ret)
		print_clock_error(shell, name, pll, ret);
	else
		shell_print(shell, "%s lock status, value = %d (%s)", pll, locked,
			    locked ? "lock" : "unlock");

	return ret;
}

static int clock_status_get_one(const struct shell *shell, const clock_compnt_mapping *info)
{
	if (info->type == CLK_TYPE_BUF_100M) {
		bool los = false;
		int ret = clock_get_los_event(info->index, &los);

		if (ret)
			print_clock_error(shell, info->name, "LOS event", ret);
		else
			shell_print(shell, "LOS event, value = %d (%s)", los,
				    los ? "loss of signal" : "normal");
		return ret;
	}

	int ret = print_lock_status(shell, info->name, "APLL", clock_get_apll_lock, info->index);

	if (info->type == CLK_TYPE_GEN_312_5M) {
		int dpll_ret = print_lock_status(shell, info->name, "DPLL", clock_get_dpll_lock,
						 info->index);
		ret = ret ? ret : dpll_ret;
	}

	return ret;
}

static int clock_status_clear_one(const struct shell *shell, const clock_compnt_mapping *info)
{
	int ret = clock_clear_los_event(info->index);

	if (ret)
		print_clock_error(shell, info->name, "clear", ret);
	else
		shell_print(shell, "%s clear success", info->name);

	return ret;
}

int clock_status_get_all(const struct shell *shell)
{
	int result = 0;

	for (uint8_t index = 0; index < CLK_COMPONENT_MAX; index++) {
		if (!clock_is_supported(index))
			continue;

		const clock_compnt_mapping *info = clock_get_info(index);
		shell_print(shell, "=== %s ===", info->name);
		int ret = clock_status_get_one(shell, info);
		result = result ? result : ret;
	}

	return result;
}

int clock_status_clear_all(const struct shell *shell)
{
	int result = 0;

	for (uint8_t index = 0; index < CLK_COMPONENT_MAX; index++) {
		const clock_compnt_mapping *info = clock_get_info(index);

		// only the clock buffers have a status to clear
		if (info->type != CLK_TYPE_BUF_100M)
			continue;

		int ret = clock_status_clear_one(shell, info);
		result = result ? result : ret;
	}

	return result;
}

static int cmd_clock_status_get(const struct shell *shell, size_t argc, char **argv)
{
	uint8_t index = 0;

	if (!strcmp(argv[1], "all"))
		return clock_status_get_all(shell);

	if (!parse_clock(shell, argv[1], &index))
		return -EINVAL;
	return clock_status_get_one(shell, clock_get_info(index));
}

static int cmd_clock_status_clear(const struct shell *shell, size_t argc, char **argv)
{
	uint8_t index = 0;

	if (!strcmp(argv[1], "all"))
		return clock_status_clear_all(shell);

	if (!parse_clock(shell, argv[1], &index))
		return -EINVAL;
	return clock_status_clear_one(shell, clock_get_info(index));
}

/* ===== Command registration ===== */
static void clock_name_entry(size_t idx, struct shell_static_entry *entry)
{
	const char *name = NULL;

	clock_name_get(MIN(idx, CLK_COMPONENT_MAX), &name);
	entry->syntax = name;
	entry->handler = NULL;
	entry->help = NULL;
	entry->subcmd = NULL;
}

static void clock_name_or_all_entry(size_t idx, struct shell_static_entry *entry)
{
	clock_name_entry(idx, entry);
	if (idx == CLK_COMPONENT_MAX)
		entry->syntax = "all";
}

SHELL_DYNAMIC_CMD_CREATE(clock_name, clock_name_entry);
SHELL_DYNAMIC_CMD_CREATE(clock_name_or_all, clock_name_or_all_entry);

SHELL_STATIC_SUBCMD_SET_CREATE(sub_clock_status_cmds,
			       SHELL_CMD_ARG(get, &clock_name_or_all, "get <clock|all>",
					     cmd_clock_status_get, 2, 0),
			       SHELL_CMD_ARG(clear, &clock_name_or_all, "clear <clock|all>",
					     cmd_clock_status_clear, 2, 0),
			       SHELL_SUBCMD_SET_END);

SHELL_STATIC_SUBCMD_SET_CREATE(
	sub_clock_cmds,
	SHELL_CMD_ARG(get, &clock_name, "get <clock> <reg-offset(hex)> <read-length(dec)>",
		      cmd_clock_get, 4, 0),
	SHELL_CMD_ARG(set, &clock_name, "set <clock> <reg-offset(hex)> <value(hex)> [value...]",
		      cmd_clock_set, 4, CLOCK_SET_MAX_VALUES - 1),
	SHELL_CMD(status, &sub_clock_status_cmds, "PLL lock / LOS event status", NULL),
	SHELL_SUBCMD_SET_END);

SHELL_CMD_REGISTER(clock, &sub_clock_cmds, "Clock commands", NULL);
