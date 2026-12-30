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
#include "plat_cpld.h"
#include "plat_bootstrap.h"
#include "shell_plat_perm_config.h"

/* STRAP_HIZ_EN is low active: 0 = CPLD strap outputs Hi-Z (manual), 1 = CPLD drives straps */
#define STRAP_HIZ_EN_BIT BIT(0)

/* CPLD latches each ASIC's MFIO16, which goes high after the ASIC samples its bootstrap pins */
static const struct {
	const char *name;
	uint8_t cpld_offset;
} asic_sample_table[] = {
	{ "HAMSA", HAMSA_MFIO16_REG },	 { "ZORA00", ZORA00_MFIO16_REG },
	{ "ZORA01", ZORA01_MFIO16_REG }, { "ZORA10", ZORA10_MFIO16_REG },
	{ "ZORA11", ZORA11_MFIO16_REG },
};

static bool bootstrap_control_manual_get(bool *is_manual)
{
	uint8_t data = 0;

	if (!plat_read_cpld(CPLD_OFFSET_MANUAL_CONTROL_STRAP, &data, 1))
		return false;

	*is_manual = !(data & STRAP_HIZ_EN_BIT);
	return true;
}

static void bootstrap_print_one(const struct shell *shell, uint8_t rail)
{
	uint8_t *name = NULL;
	int drive_level = -1;

	if (!strap_name_get(rail, &name) || !get_bootstrap_change_drive_level(rail, &drive_level)) {
		shell_error(shell, "Can't get bootstrap by rail index: %d", rail);
		return;
	}

	shell_print(shell, "%-4d|%-40s|0x%-23.2x", rail, name, drive_level);
}

static int cmd_bootstrap_get(const struct shell *shell, size_t argc, char **argv)
{
	if (!strcmp(argv[1], "all")) {
		bool is_manual = false;

		if (bootstrap_control_manual_get(&is_manual))
			shell_print(shell, "control_manual: %s",
				    is_manual ? "enable (Hi-Z, values below not driven by CPLD)" :
						"disable (CPLD drive)");
		else
			shell_error(shell, "control_manual: can't read CPLD 0x%02x",
				    CPLD_OFFSET_MANUAL_CONTROL_STRAP);

		shell_print(shell, "%-4s|%-40s|%-25s", "id", "strap name", "hex-value");
		for (uint8_t i = 0; i < get_strap_index_max(); i++)
			bootstrap_print_one(shell, i);
		return 0;
	}

	uint8_t rail;
	if (!strap_enum_get(argv[1], &rail)) {
		shell_error(shell, "Invalid rail name: %s", argv[1]);
		return -EINVAL;
	}

	shell_print(shell, "%-4s|%-40s|%-25s", "id", "strap name", "hex-value");
	bootstrap_print_one(shell, rail);
	return 0;
}

static bool bootstrap_set_one(uint8_t rail, uint8_t level, bool is_perm, bool is_default)
{
	uint8_t change_setting_value = 0;

	if (!set_bootstrap_table_and_user_settings(rail, &change_setting_value, level, is_perm,
						   is_default))
		return false;

	// write change_setting_value to cpld, gpio or io-exp
	return set_bootstrap_val_to_device(rail, change_setting_value);
}

static int cmd_bootstrap_set(const struct shell *shell, size_t argc, char **argv)
{
	bool is_perm = false;

	if (argc == 4) {
		if (strcmp(argv[3], "perm")) {
			shell_error(shell, "The last argument must be <perm>");
			return -EINVAL;
		}
		is_perm = true;
	}

	if (!strcmp(argv[1], "all")) {
		if (strcmp(argv[2], "default") || is_perm) {
			shell_error(shell, "Only support bootstrap set all default");
			return -EINVAL;
		}

		bool all_success = true;
		for (uint8_t i = 0; i < get_strap_index_max(); i++) {
			if (!bootstrap_set_one(i, 0, false, true)) {
				shell_error(shell, "bootstrap[%2d] set default failed", i);
				all_success = false;
			}
		}

		if (all_success)
			shell_print(shell, "Set all bootstrap to default");
		return all_success ? 0 : -EIO;
	}

	uint8_t rail;
	if (!strap_enum_get(argv[1], &rail)) {
		shell_error(shell, "Invalid rail name: %s", argv[1]);
		return -EINVAL;
	}

	bool is_default = !strcmp(argv[2], "default");
	uint8_t level = 0;
	if (!is_default) {
		char *end = NULL;
		unsigned long val = strtoul(argv[2], &end, 16);
		if ((end == argv[2]) || (*end != '\0') || (val > 0xFF)) {
			shell_error(shell, "Invalid hex-value: %s", argv[2]);
			return -EINVAL;
		}
		level = (uint8_t)val;
	}

	// EVB MFIO6/8/10 are input (not driven) while their ASIC's TEST_STRAP is 0
	uint8_t test_strap = 0;
	int test_mode = 0;
	if (get_mfio_6_8_10_test_strap(rail, &test_strap) &&
	    get_bootstrap_change_drive_level(test_strap, &test_mode) && (test_mode == 0)) {
		uint8_t *name = NULL;
		strap_name_get(test_strap, &name);
		shell_error(shell, "Can't change due to %s is 0",
			    name ? (char *)name : "TEST_STRAP");
		return -EPERM;
	}

	if (!bootstrap_set_one(rail, level, is_perm, is_default)) {
		shell_error(shell, "plat bootstrap set failed");
		return -EIO;
	}

	shell_print(shell, "Set %s %s, %svolatile", argv[1], argv[2], is_perm ? "non-" : "");
	return 0;
}

int bootstrap_perm_print(const struct shell *shell)
{
	int count = 0;

	for (uint8_t i = 0; i < get_strap_index_max(); i++) {
		uint8_t *name = NULL;
		uint8_t value = 0;

		if (!bootstrap_perm_get(i, &value) || !strap_name_get(i, &name))
			continue;

		shell_print(shell, "%s : 0x%02x", name, value);
		count++;
	}

	return count;
}

static void strap_name_entry_get(size_t idx, struct shell_static_entry *entry)
{
	uint8_t *name = NULL;

	if (idx == 0)
		name = (uint8_t *)"all";
	else
		strap_name_get((uint8_t)(idx - 1), &name);

	entry->syntax = (const char *)name;
	entry->handler = NULL;
	entry->help = NULL;
	entry->subcmd = NULL;
}

SHELL_DYNAMIC_CMD_CREATE(strap_name, strap_name_entry_get);

static int cmd_bootstrap_control_manual_status(const struct shell *shell, size_t argc, char **argv)
{
	bool is_manual = false;

	if (!bootstrap_control_manual_get(&is_manual)) {
		shell_error(shell, "Can't read CPLD 0x%02x", CPLD_OFFSET_MANUAL_CONTROL_STRAP);
		return -EIO;
	}

	shell_print(shell, "control_manual: %s",
		    is_manual ? "enable (Hi-Z)" : "disable (CPLD drive)");
	return 0;
}

static int bootstrap_control_manual_set(const struct shell *shell, bool is_manual)
{
	// low active: manual (Hi-Z) = 0
	if (!plat_update_cpld(CPLD_OFFSET_MANUAL_CONTROL_STRAP, STRAP_HIZ_EN_BIT,
			      is_manual ? 0 : STRAP_HIZ_EN_BIT)) {
		shell_error(shell, "Can't write CPLD 0x%02x", CPLD_OFFSET_MANUAL_CONTROL_STRAP);
		return -EIO;
	}

	shell_print(shell, "control_manual: %s", is_manual ? "enable" : "disable");
	return 0;
}

static int cmd_bootstrap_control_manual_enable(const struct shell *shell, size_t argc, char **argv)
{
	return bootstrap_control_manual_set(shell, true);
}

static int cmd_bootstrap_control_manual_disable(const struct shell *shell, size_t argc, char **argv)
{
	return bootstrap_control_manual_set(shell, false);
}

static int cmd_bootstrap_asic_sample_status(const struct shell *shell, size_t argc, char **argv)
{
	int ret = 0;

	for (uint8_t i = 0; i < ARRAY_SIZE(asic_sample_table); i++) {
		uint8_t data = 0;

		if (!plat_read_cpld(asic_sample_table[i].cpld_offset, &data, 1)) {
			shell_error(shell, "%s: can't read CPLD 0x%02x", asic_sample_table[i].name,
				    asic_sample_table[i].cpld_offset);
			ret = -EIO;
			continue;
		}

		bool is_sampled = data & ASIC_MFIO16_LATCH_BIT;
		shell_print(shell, "%-6s : %d (%s)", asic_sample_table[i].name, is_sampled,
			    is_sampled ? "sampled" : "not sampled");
	}

	return ret;
}

SHELL_STATIC_SUBCMD_SET_CREATE(sub_bootstrap_control_manual_cmds,
			       SHELL_CMD_ARG(enable, NULL, "CPLD strap outputs Hi-Z (manual)",
					     cmd_bootstrap_control_manual_enable, 1, 0),
			       SHELL_CMD_ARG(disable, NULL, "CPLD drives straps",
					     cmd_bootstrap_control_manual_disable, 1, 0),
			       SHELL_CMD_ARG(status, NULL, "show control manual status",
					     cmd_bootstrap_control_manual_status, 1, 0),
			       SHELL_SUBCMD_SET_END);

SHELL_STATIC_SUBCMD_SET_CREATE(
	sub_bootstrap_cmds,
	SHELL_CMD_ARG(get, &strap_name, "get all|<strap-name>", cmd_bootstrap_get, 2, 0),
	SHELL_CMD_ARG(set, &strap_name,
		      "set <strap-name> <hex-value>|default [perm], set all default",
		      cmd_bootstrap_set, 3, 1),
	SHELL_CMD(control_manual, &sub_bootstrap_control_manual_cmds,
		  "manual strap control (STRAP_HIZ_EN)", NULL),
	SHELL_CMD_ARG(asic_sample_status, NULL,
		      "show whether each ASIC has sampled its bootstrap pins (MFIO16 latch)",
		      cmd_bootstrap_asic_sample_status, 1, 0),
	SHELL_SUBCMD_SET_END);

SHELL_CMD_REGISTER(bootstrap, &sub_bootstrap_cmds,
		   "bootstrap get/set/control_manual/asic_sample_status commands", NULL);
