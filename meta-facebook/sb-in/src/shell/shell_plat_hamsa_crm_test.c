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

/*
 * TEMPORARY bring-up test for HAMSA CRM UART (G11 SINE / F11 SOUTE).
 *
 * SINE/SOUTE belong to the host-side UART E (16550 compatible), not a core
 * CR_UART. The core reaches it through the "Core Access to Host Modules"
 * (HMIB/C2H) bridge at 0x4000E000. This file only exists so EA can probe the
 * signal; the real driver should come from Nuvoton.
 *
 * Spec references: NPCM400F rev 0.91
 *   - C2H bridge registers / access sequence: section 5.2, p.705-712
 *   - UART E logical device (LDN 09h): section 6.1.16, p.862-863
 *   - UART port registers (UCR/USR/UFR...): section 6.3, p.986
 *   - DEVALT66 (SINE/SOUTE select), DEVALT10[3] (I3C4 select)
 *   - RSTCTL.PLTRST_MODE: section 3.2.9 (PLTRST# -> Host Hardware reset)
 *   - SIOCF9.CKEN/CKVALID (SIO_CLK): section 3.3.2
 *
 * PLTRST# (G2) must be deasserted (high) for the host modules to run. On the
 * rework board G2 is wired to one MMC GPIO output; "pltrst <gpio_num> <0|1>"
 * drives it and "bringup <gpio_num>" does assert -> deassert -> init -> probe.
 * gpio_num = group index * 8 + bit, as used by the platform GPIO table.
 */

#include <zephyr.h>
#include <stdlib.h>
#include <string.h>
#include <sys/sys_io.h>
#include <shell/shell.h>
#include "hal_gpio.h"

/* SCFG */
#define SCFG_BASE DT_REG_ADDR_BY_NAME(DT_NODELABEL(scfg), scfg)
#define SCFG_RSTCTL 0x02
#define RSTCTL_PLTRST_MODE BIT(5)
#define SCFG_DEVALT10 0x0B
#define DEVALT10_I3C4_SL BIT(3)
#define SCFG_DEVALT66 0x66
#define DEVALT66_SINE_SL BIT(0)
#define DEVALT66_SOUTE_SL BIT(1)

/* MSWC: MSWCTL1 bit1 HPWRON (PWRGD high), bit2 PLTRST_ACT (PLTRST# low) */
#define MSWC_BASE DT_REG_ADDR_BY_NAME(DT_NODELABEL(host_sub), mswc)
#define MSWC_MSWCTL1 0x00
#define MSWCTL1_HPWRON BIT(1)
#define MSWCTL1_PLTRST_ACT BIT(2)

/* Core Access to Host Modules (C2H / HMIB) */
#define C2H_BASE DT_REG_ADDR_BY_NAME(DT_NODELABEL(host_sub), c2h)
#define C2H_IHIOA 0x00
#define C2H_IHD 0x02
#define C2H_LKSIOHA 0x04
#define C2H_CRSMAE 0x08
#define C2H_SIBCTRL 0x0A
#define C2H_LKSIOHA2 0x0C
#define SIBCTRL_CSAE BIT(0)
#define SIBCTRL_CSRD BIT(1)
#define SIBCTRL_CSWR BIT(2)
#define LKSIOHA_LKCFG BIT(0)
#define LKSIOHA2_LKUARTE BIT(2)
#define C2H_TIMEOUT_US 1000

/* Core Access Select values (spec p.712 encodes them as a 5-bit field) */
#define CRSMAE_CFG 0x01
#define CRSMAE_UARTE_DEFAULT 0x13

/* SuperI/O configuration space */
#define CFG_LDN 0x07
#define CFG_LU_PWD 0x19
#define LU_PWD_URE BIT(4) /* 1: UART E not powered down */
#define CFG_SIOCF1 0x23
#define CFG_SIOCF9 0x29
#define SIOCF9_CKEN BIT(2)
#define SIOCF9_CKVALID BIT(3)
#define SIO_CLK_TIMEOUT_MS 100
#define CFG_ACTIVATE 0x30
#define CFG_BASE_MSB 0x60
#define CFG_BASE_LSB 0x61
#define CFG_UARTE_CLKSL 0xF0
#define UARTE_LDN 0x09
#define UARTE_IO_BASE 0x02E8

/* UART E (16550-style) registers, offset from its I/O base */
#define UART_TBR 0x00 /* write: TX data, read: RX data */
#define UART_BLL 0x00 /* when UCR.BDLAB = 1 */
#define UART_ICR 0x01
#define UART_BLH 0x01 /* when UCR.BDLAB = 1 */
#define UART_UFR 0x02 /* write only */
#define UART_UCR 0x03
#define UART_USR 0x05
#define UCR_BDLAB BIT(7)
#define UCR_8N1 0x03
#define UFR_FIFO_EN_RESET 0x07
#define USR_RDR BIT(0)
#define USR_TBRE BIT(5)

/* Default clock source CLKSL=00: 1.8462 MHz = 16 * 115385 */
#define UARTE_CLK_DIV_BASE 115385

static uint16_t crsmae_uarte = CRSMAE_UARTE_DEFAULT;

static bool c2h_wait_clear(uint8_t mask)
{
	for (int i = 0; i < C2H_TIMEOUT_US; i++) {
		if (!(sys_read8(C2H_BASE + C2H_SIBCTRL) & mask)) {
			return true;
		}
		k_busy_wait(1);
	}
	return false;
}

static int c2h_access(uint16_t module, uint8_t offset, uint8_t *val, bool is_write)
{
	int ret = 0;
	int key = irq_lock();

	sys_write8(sys_read8(C2H_BASE + C2H_SIBCTRL) | SIBCTRL_CSAE, C2H_BASE + C2H_SIBCTRL);
	if (!c2h_wait_clear(SIBCTRL_CSRD | SIBCTRL_CSWR)) {
		ret = -EBUSY;
		goto out;
	}

	sys_write16(module, C2H_BASE + C2H_CRSMAE);
	sys_write16(offset, C2H_BASE + C2H_IHIOA);

	if (is_write) {
		sys_write8(*val, C2H_BASE + C2H_IHD);
		if (!c2h_wait_clear(SIBCTRL_CSWR)) {
			ret = -ETIMEDOUT;
		}
	} else {
		sys_write8(sys_read8(C2H_BASE + C2H_SIBCTRL) | SIBCTRL_CSRD,
			   C2H_BASE + C2H_SIBCTRL);
		if (!c2h_wait_clear(SIBCTRL_CSRD)) {
			ret = -ETIMEDOUT;
		} else {
			*val = sys_read8(C2H_BASE + C2H_IHD);
		}
	}

out:
	sys_write16(0, C2H_BASE + C2H_CRSMAE);
	irq_unlock(key);
	return ret;
}

static int c2h_write(uint16_t module, uint8_t offset, uint8_t val)
{
	return c2h_access(module, offset, &val, true);
}

static int c2h_read(uint16_t module, uint8_t offset, uint8_t *val)
{
	return c2h_access(module, offset, val, false);
}

/* Configuration space is an index (offset 0) / data (offset 1) pair */
static int cfg_write(uint8_t index, uint8_t val)
{
	int ret = c2h_write(CRSMAE_CFG, 0, index);
	return ret ? ret : c2h_write(CRSMAE_CFG, 1, val);
}

static int cfg_read(uint8_t index, uint8_t *val)
{
	int ret = c2h_write(CRSMAE_CFG, 0, index);
	return ret ? ret : c2h_read(CRSMAE_CFG, 1, val);
}

static int uarte_write(uint8_t offset, uint8_t val)
{
	return c2h_write(crsmae_uarte, offset, val);
}

static int uarte_read(uint8_t offset, uint8_t *val)
{
	return c2h_read(crsmae_uarte, offset, val);
}

#define CHECK(shell, expr)                                                                         \
	do {                                                                                       \
		int __ret = (expr);                                                                \
		if (__ret) {                                                                       \
			shell_error(shell, "%s failed (%d)", #expr, __ret);                        \
			return __ret;                                                              \
		}                                                                                  \
	} while (0)

static int cmd_crm_init(const struct shell *shell, size_t argc, char **argv)
{
	uint32_t baud = (argc > 1) ? strtoul(argv[1], NULL, 0) : 57600;
	uint16_t div;
	uint8_t val;

	if (argc > 2) {
		crsmae_uarte = strtoul(argv[2], NULL, 16);
	}

	if (baud == 0 || baud > UARTE_CLK_DIV_BASE) {
		shell_error(shell, "Invalid baud rate %u", baud);
		return -EINVAL;
	}
	div = (UARTE_CLK_DIV_BASE + baud / 2) / baud;

	/*
	 * RSTCTL.PLTRST_MODE is left as is: PLTRST# is now driven by a GPIO.
	 * Use "rstmode" to experiment with it.
	 */

	/* Pinmux: G11/F11 -> SINE/SOUTE (I3C4 must not be selected) */
	sys_write8(sys_read8(SCFG_BASE + SCFG_DEVALT10) & ~DEVALT10_I3C4_SL,
		   SCFG_BASE + SCFG_DEVALT10);
	sys_write8(sys_read8(SCFG_BASE + SCFG_DEVALT66) | DEVALT66_SINE_SL | DEVALT66_SOUTE_SL,
		   SCFG_BASE + SCFG_DEVALT66);

	/* Block host access to CFG and UART E, only the core uses them */
	sys_write16(sys_read16(C2H_BASE + C2H_LKSIOHA) | LKSIOHA_LKCFG, C2H_BASE + C2H_LKSIOHA);
	sys_write16(sys_read16(C2H_BASE + C2H_LKSIOHA2) | LKSIOHA2_LKUARTE,
		    C2H_BASE + C2H_LKSIOHA2);

	/* SIO_CLK must be enabled and valid for the host modules */
	CHECK(shell, cfg_read(CFG_SIOCF9, &val));
	if (!(val & SIOCF9_CKEN)) {
		CHECK(shell, cfg_write(CFG_SIOCF9, val | SIOCF9_CKEN));
	}
	for (int i = 0; i < SIO_CLK_TIMEOUT_MS; i++) {
		CHECK(shell, cfg_read(CFG_SIOCF9, &val));
		if (val & SIOCF9_CKVALID) {
			break;
		}
		k_msleep(1);
	}
	shell_print(shell, "SIOCF9 0x%02x: CKEN %d, CKVALID %d", val, !!(val & SIOCF9_CKEN),
		    !!(val & SIOCF9_CKVALID));

	/* UART E power and logical device setup */
	CHECK(shell, cfg_read(CFG_LU_PWD, &val));
	CHECK(shell, cfg_write(CFG_LU_PWD, val | LU_PWD_URE));
	CHECK(shell, cfg_write(CFG_LDN, UARTE_LDN));
	CHECK(shell, cfg_write(CFG_BASE_MSB, UARTE_IO_BASE >> 8));
	CHECK(shell, cfg_write(CFG_BASE_LSB, UARTE_IO_BASE & 0xFF));
	CHECK(shell, cfg_write(CFG_UARTE_CLKSL, 0x00));
	CHECK(shell, cfg_write(CFG_ACTIVATE, 0x01));

	/* UART E line setup: baud divisor, 8N1, FIFO */
	CHECK(shell, uarte_write(UART_UCR, UCR_BDLAB));
	CHECK(shell, uarte_write(UART_BLL, div & 0xFF));
	CHECK(shell, uarte_write(UART_BLH, div >> 8));
	CHECK(shell, uarte_write(UART_UCR, UCR_8N1));
	CHECK(shell, uarte_write(UART_UFR, UFR_FIFO_EN_RESET));
	CHECK(shell, uarte_write(UART_ICR, 0x00));

	CHECK(shell, uarte_read(UART_UCR, &val));
	shell_print(shell, "UART E init: baud %u (div %u), CRSMAE 0x%02x, UCR readback 0x%02x %s",
		    baud, div, crsmae_uarte, val, (val == UCR_8N1) ? "OK" : "(expected 0x03)");

	return 0;
}

static int cmd_crm_regs(const struct shell *shell, size_t argc, char **argv)
{
	uint8_t val = sys_read8(MSWC_BASE + MSWC_MSWCTL1);

	shell_print(shell, "MSWCTL1 0x%02x: HPWRON %d (1 = PWRGD high), PLTRST_ACT %d (1 = PLTRST# low)",
		    val, !!(val & MSWCTL1_HPWRON), !!(val & MSWCTL1_PLTRST_ACT));
	shell_print(shell, "RSTCTL 0x%02x, DEVALT10 0x%02x, DEVALT66 0x%02x",
		    sys_read8(SCFG_BASE + SCFG_RSTCTL), sys_read8(SCFG_BASE + SCFG_DEVALT10),
		    sys_read8(SCFG_BASE + SCFG_DEVALT66));
	shell_print(shell, "SIBCTRL 0x%02x, LKSIOHA 0x%04x, LKSIOHA2 0x%04x, CRSMAE(UART E) 0x%02x",
		    sys_read8(C2H_BASE + C2H_SIBCTRL), sys_read16(C2H_BASE + C2H_LKSIOHA),
		    sys_read16(C2H_BASE + C2H_LKSIOHA2), crsmae_uarte);

	CHECK(shell, cfg_read(CFG_SIOCF1, &val));
	shell_print(shell, "CFG SIOCF1(23h) 0x%02x (bit0 GLOBEN)", val);
	CHECK(shell, cfg_read(CFG_SIOCF9, &val));
	shell_print(shell, "CFG SIOCF9(29h) 0x%02x (bit2 CKEN, bit3 CKVALID)", val);
	CHECK(shell, cfg_read(CFG_LU_PWD, &val));
	shell_print(shell, "CFG LU_PWD(19h) 0x%02x (bit4 URE_PWD, 1 = on)", val);

	CHECK(shell, cfg_write(CFG_LDN, UARTE_LDN));
	CHECK(shell, cfg_read(CFG_LDN, &val));
	shell_print(shell, "CFG LDN(07h) 0x%02x (expect 0x09)", val);
	CHECK(shell, cfg_read(CFG_ACTIVATE, &val));
	shell_print(shell, "CFG LDN9 30h 0x%02x (activate)", val);
	CHECK(shell, cfg_read(CFG_BASE_MSB, &val));
	shell_print(shell, "CFG LDN9 60h 0x%02x", val);
	CHECK(shell, cfg_read(CFG_BASE_LSB, &val));
	shell_print(shell, "CFG LDN9 61h 0x%02x", val);
	CHECK(shell, cfg_read(CFG_UARTE_CLKSL, &val));
	shell_print(shell, "CFG LDN9 F0h 0x%02x (clock source)", val);

	CHECK(shell, uarte_read(UART_UCR, &val));
	shell_print(shell, "UART E UCR(03h) 0x%02x", val);
	CHECK(shell, uarte_read(UART_USR, &val));
	shell_print(shell, "UART E USR(05h) 0x%02x", val);

	return 0;
}

static int cmd_crm_send(const struct shell *shell, size_t argc, char **argv)
{
	uint32_t sent = 0;
	uint8_t usr;

	for (size_t i = 1; i <= argc; i++) {
		const char *p;
		const char *crlf = "\r\n";

		if (i < argc) {
			p = argv[i];
		} else {
			p = crlf;
		}

		for (; *p; p++) {
			/* Wait for the TX buffer to be empty */
			int retry = 1000;
			do {
				CHECK(shell, uarte_read(UART_USR, &usr));
				if (usr & USR_TBRE) {
					break;
				}
				k_busy_wait(10);
			} while (--retry);

			if (!retry) {
				shell_error(shell, "TX timeout, USR 0x%02x, sent %u bytes", usr, sent);
				return -ETIMEDOUT;
			}

			CHECK(shell, uarte_write(UART_TBR, *p));
			sent++;
		}

		if (i + 1 < argc) {
			CHECK(shell, uarte_write(UART_TBR, ' '));
			sent++;
		}
	}

	shell_print(shell, "Sent %u bytes to UART E", sent);
	return 0;
}

static int cmd_crm_read(const struct shell *shell, size_t argc, char **argv)
{
	uint32_t cnt = 0;
	uint8_t usr, data;

	while (cnt < 256) {
		CHECK(shell, uarte_read(UART_USR, &usr));
		if (!(usr & USR_RDR)) {
			break;
		}
		CHECK(shell, uarte_read(UART_TBR, &data));
		shell_fprintf(shell, SHELL_NORMAL, "%02x ", data);
		cnt++;
	}

	shell_print(shell, "\r\nRead %u bytes from UART E (last USR 0x%02x)", cnt, usr);
	return 0;
}

/*
 * Write/read back UDR (07h, user scratch register, no side effect) through a
 * given Core Access Select value, to find out whether writes to the selected
 * module stick. Default list = spec encodings of UART A/B/C/D/E/F.
 */
static int cmd_crm_probe(const struct shell *shell, size_t argc, char **argv)
{
	static const uint16_t def_list[] = { 0x03, 0x04, 0x11, 0x12, 0x13, 0x14 };
	static const char *const def_name[] = { "UART A", "UART B", "UART C",
						"UART D", "UART E", "UART F" };
	size_t cnt = (argc > 1) ? (argc - 1) : ARRAY_SIZE(def_list);

	shell_print(shell, "%-8s %-7s %-10s %-10s %-6s %-6s %s", "crsmae", "module", "UDR wr",
		    "UDR rd", "USR", "UCR", "result");

	for (size_t i = 0; i < cnt; i++) {
		uint16_t sel = (argc > 1) ? strtoul(argv[i + 1], NULL, 16) : def_list[i];
		uint8_t pattern = 0xA5 ^ (uint8_t)sel;
		uint8_t udr = 0, usr = 0, ucr = 0;
		int ret;

		ret = c2h_write(sel, 0x07, pattern);
		ret |= c2h_read(sel, 0x07, &udr);
		ret |= c2h_read(sel, UART_USR, &usr);
		ret |= c2h_read(sel, UART_UCR, &ucr);

		shell_print(shell, "0x%-6x %-7s 0x%-8x 0x%-8x 0x%-4x 0x%-4x %s", sel,
			    (argc > 1) ? "-" : def_name[i], pattern, udr, usr, ucr,
			    ret ? "C2H ERROR" : ((udr == pattern) ? "WRITE OK" : "no stick"));
	}

	return 0;
}

static void print_pltrst_state(const struct shell *shell)
{
	uint8_t val = sys_read8(MSWC_BASE + MSWC_MSWCTL1);

	shell_print(shell, "MSWCTL1 0x%02x: PLTRST_ACT %d (%s), HPWRON %d, RSTCTL 0x%02x", val,
		    !!(val & MSWCTL1_PLTRST_ACT),
		    (val & MSWCTL1_PLTRST_ACT) ? "PLTRST# asserted" : "PLTRST# deasserted",
		    !!(val & MSWCTL1_HPWRON), sys_read8(SCFG_BASE + SCFG_RSTCTL));
}

/* cfg: gpio_set() per plat_gpio_cfg, pu: input + internal pull-up, pp: push-pull high */
enum pltrst_high_mode { PLTRST_HIGH_CFG, PLTRST_HIGH_PU, PLTRST_HIGH_PP };
static const char *const pltrst_high_mode_name[] = { "cfg", "pu", "pp" };
static uint8_t pltrst_high_mode = PLTRST_HIGH_CFG;

static int pltrst_drive(const struct shell *shell, uint8_t gpio_num, uint8_t level)
{
	if (gpio_num >= TOTAL_GPIO_NUM) {
		shell_error(shell, "Invalid gpio number %u", gpio_num);
		return -EINVAL;
	}

	if (level == GPIO_HIGH && pltrst_high_mode == PLTRST_HIGH_PU) {
		CHECK(shell, gpio_conf(gpio_num, GPIO_INPUT | GPIO_PULL_UP));
	} else if (level == GPIO_HIGH && pltrst_high_mode == PLTRST_HIGH_PP) {
		CHECK(shell, gpio_conf(gpio_num, GPIO_OUTPUT_HIGH));
	} else {
		CHECK(shell, gpio_conf(gpio_num, GPIO_OUTPUT));
		CHECK(shell, gpio_set(gpio_num, level));
	}
	k_msleep(1);
	shell_print(shell, "GPIO %u -> %s (PLTRST# %s), high mode %s, pin reads %d", gpio_num,
		    level ? "high" : "low", level ? "deassert" : "assert",
		    pltrst_high_mode_name[pltrst_high_mode], gpio_get(gpio_num));
	return 0;
}

/* highmode [cfg|pu|pp]: how pltrst/bringup drive high */
static int cmd_crm_highmode(const struct shell *shell, size_t argc, char **argv)
{
	if (argc > 1) {
		int i;

		for (i = 0; i < ARRAY_SIZE(pltrst_high_mode_name); i++) {
			if (!strcmp(argv[1], pltrst_high_mode_name[i])) {
				pltrst_high_mode = i;
				break;
			}
		}
		if (i == ARRAY_SIZE(pltrst_high_mode_name)) {
			shell_error(shell, "Usage: highmode [cfg|pu|pp]");
			return -EINVAL;
		}
	}
	shell_print(shell, "high mode: %s", pltrst_high_mode_name[pltrst_high_mode]);
	return 0;
}

/* pltrst [gpio_num [0|1]]: show internal PLTRST state, or drive the GPIO wired to G2 */
static int cmd_crm_pltrst(const struct shell *shell, size_t argc, char **argv)
{
	if (argc == 3) {
		int ret = pltrst_drive(shell, strtoul(argv[1], NULL, 0),
				       strtoul(argv[2], NULL, 0) ? GPIO_HIGH : GPIO_LOW);
		if (ret) {
			return ret;
		}
		k_msleep(1);
	} else if (argc == 2) {
		shell_print(shell, "GPIO %s level %d", argv[1],
			    gpio_get(strtoul(argv[1], NULL, 0)));
	}

	print_pltrst_state(shell);
	return 0;
}

/* rstmode [0|1]: RSTCTL.PLTRST_MODE, 1 = PLTRST# does not cause Host Hardware reset */
static int cmd_crm_rstmode(const struct shell *shell, size_t argc, char **argv)
{
	if (argc > 1) {
		uint8_t val = sys_read8(SCFG_BASE + SCFG_RSTCTL) & ~RSTCTL_PLTRST_MODE;

		if (strtoul(argv[1], NULL, 0)) {
			val |= RSTCTL_PLTRST_MODE;
		}
		sys_write8(val, SCFG_BASE + SCFG_RSTCTL);
	}

	shell_print(shell, "RSTCTL 0x%02x, PLTRST_MODE %d", sys_read8(SCFG_BASE + SCFG_RSTCTL),
		    !!(sys_read8(SCFG_BASE + SCFG_RSTCTL) & RSTCTL_PLTRST_MODE));
	return 0;
}

/* cfg <index_hex> [value_hex]: raw SuperI/O configuration register access */
static int cmd_crm_cfg(const struct shell *shell, size_t argc, char **argv)
{
	uint8_t index = strtoul(argv[1], NULL, 16);
	uint8_t val;

	if (argc > 2) {
		CHECK(shell, cfg_write(index, strtoul(argv[2], NULL, 16)));
	}
	CHECK(shell, cfg_read(index, &val));
	shell_print(shell, "CFG %02xh = 0x%02x", index, val);
	return 0;
}

/* bringup <gpio_num> [baud]: PLTRST# assert -> deassert, then init + probe */
static int cmd_crm_bringup(const struct shell *shell, size_t argc, char **argv)
{
	uint8_t gpio_num = strtoul(argv[1], NULL, 0);
	char *init_argv[] = { "init", (argc > 2) ? argv[2] : "57600" };

	CHECK(shell, pltrst_drive(shell, gpio_num, GPIO_LOW));
	k_msleep(10);
	print_pltrst_state(shell);

	CHECK(shell, pltrst_drive(shell, gpio_num, GPIO_HIGH));
	k_msleep(10);
	print_pltrst_state(shell);

	CHECK(shell, cmd_crm_init(shell, ARRAY_SIZE(init_argv), init_argv));
	return cmd_crm_probe(shell, 1, NULL);
}

/* gpioregs <gpio_num>: byte-wise GPIO port registers ("md" reads 32 bits, which is not valid here) */
static int cmd_crm_gpioregs(const struct shell *shell, size_t argc, char **argv)
{
	static const char *const reg_name[] = { "PDOUT", "PDIN", "PDIR",  "PPULL",
						"PPUD",	 "PENVDD", "PTYPE" };
	uint32_t gpio_num = strtoul(argv[1], NULL, 0);

	if (gpio_num >= TOTAL_GPIO_NUM) {
		shell_error(shell, "Invalid gpio number %u", gpio_num);
		return -EINVAL;
	}

	uint32_t base = GPIO_GROUP_REG_ACCESS[gpio_num / GPIO_GROUP_SIZE];
	uint8_t bit = gpio_num % GPIO_GROUP_SIZE;

	shell_print(shell, "GPIO%X%u (num %u), port base 0x%08x", gpio_num / GPIO_GROUP_SIZE, bit,
		    gpio_num, base);
	for (int i = 0; i < ARRAY_SIZE(reg_name); i++) {
		uint8_t val = sys_read8(base + i);

		shell_print(shell, "  %-6s 0x%02x, this pin: %d", reg_name[i], val,
			    !!(val & BIT(bit)));
	}
	return 0;
}

SHELL_STATIC_SUBCMD_SET_CREATE(
	sub_hamsa_crm_cmds,
	SHELL_CMD_ARG(gpioregs, NULL, "Dump GPIO port registers: gpioregs <gpio_num>",
		      cmd_crm_gpioregs, 2, 0),
	SHELL_CMD_ARG(bringup, NULL,
		      "PLTRST# low->high via GPIO, then init + probe: bringup <gpio_num> [baud]",
		      cmd_crm_bringup, 2, 1),
	SHELL_CMD_ARG(pltrst, NULL,
		      "Show PLTRST state / drive G2 GPIO: pltrst [gpio_num [0|1]]",
		      cmd_crm_pltrst, 1, 2),
	SHELL_CMD_ARG(highmode, NULL, "How pltrst/bringup drive high: highmode [cfg|pu|pp]",
		      cmd_crm_highmode, 1, 1),
	SHELL_CMD_ARG(rstmode, NULL, "Get/set RSTCTL.PLTRST_MODE: rstmode [0|1]",
		      cmd_crm_rstmode, 1, 1),
	SHELL_CMD_ARG(cfg, NULL, "Raw SIO config register: cfg <index_hex> [value_hex]",
		      cmd_crm_cfg, 2, 1),
	SHELL_CMD_ARG(probe, NULL,
		      "Check write/readback of UDR(07h) per module: probe [crsmae_hex...]",
		      cmd_crm_probe, 1, SHELL_OPT_ARG_MAX),
	SHELL_CMD_ARG(init, NULL, "Init UART E via C2H: init [baud=57600] [crsmae_hex=13]",
		      cmd_crm_init, 1, 2),
	SHELL_CMD(regs, NULL, "Dump UART E related registers", cmd_crm_regs),
	SHELL_CMD_ARG(send, NULL, "Send text + CRLF to UART E: send [text...]", cmd_crm_send, 1,
		      SHELL_OPT_ARG_MAX),
	SHELL_CMD(read, NULL, "Read pending RX bytes from UART E (hex)", cmd_crm_read),
	SHELL_SUBCMD_SET_END);

SHELL_CMD_REGISTER(hamsa_crm, &sub_hamsa_crm_cmds, "TEMP: HAMSA CRM UART (UART E) bring-up test",
		   NULL);
