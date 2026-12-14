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
 * HAMSA UART passthrough.
 *
 * The MMC console (uart0, H4/H3) is reached from the BMC. The HAMSA ASIC
 * UARTs are wired to other MMC CR_UARTs. Each HAMSA UART is captured into a
 * ring buffer in the background; "hamsa_uart console <ch>" bridges the MMC
 * console to that channel until Ctrl-] is pressed.
 */

#include <zephyr.h>
#include <device.h>
#include <string.h>
#include <stdlib.h>
#include <drivers/uart.h>
#include <sys/ring_buffer.h>
#include <shell/shell.h>
#include <logging/log.h>
#include <logging/log_backend.h>

LOG_MODULE_REGISTER(shell_hamsa_uart);

#define HAMSA_UART_RX_BUF_SIZE 2048
#define HAMSA_UART_ESCAPE_CHAR 0x1D /* Ctrl-], may be eaten by the BMC console client */
#define HAMSA_UART_ESCAPE_SEQ_CHAR '+' /* "+++" also exits */
#define HAMSA_UART_ESCAPE_SEQ_LEN 3

struct hamsa_uart_ch {
	const char *name;
	const struct device *dev;
	struct ring_buf rb;
	uint8_t buf[HAMSA_UART_RX_BUF_SIZE];
	uint32_t drop_cnt;
	uint32_t rx_total; /* bytes received from ASIC */
	uint32_t tx_total; /* bytes sent to ASIC */
	bool ready;
};

static struct hamsa_uart_ch hamsa_uart_chs[] = {
#if DT_NODE_HAS_STATUS(DT_NODELABEL(uart1), okay)
	{ .name = "HAMSA_UART0", .dev = DEVICE_DT_GET(DT_NODELABEL(uart1)) },
#endif
#if DT_NODE_HAS_STATUS(DT_NODELABEL(uart2), okay)
	{ .name = "HAMSA_UART1", .dev = DEVICE_DT_GET(DT_NODELABEL(uart2)) },
#endif
#if DT_NODE_HAS_STATUS(DT_NODELABEL(uart3), okay)
	{ .name = "HAMSA_UART2", .dev = DEVICE_DT_GET(DT_NODELABEL(uart3)) },
#endif
};

static void hamsa_uart_isr(const struct device *dev, void *user_data)
{
	struct hamsa_uart_ch *ch = user_data;
	uint8_t tmp[16];

	while (uart_irq_update(dev) && uart_irq_rx_ready(dev)) {
		int len = uart_fifo_read(dev, tmp, sizeof(tmp));
		if (len <= 0) {
			break;
		}

		/* ISR is the only producer; drop new bytes when the buffer is full */
		uint32_t put = ring_buf_put(&ch->rb, tmp, len);
		ch->rx_total += len;
		ch->drop_cnt += (len - put);
	}
}

static int hamsa_uart_init(const struct device *arg)
{
	ARG_UNUSED(arg);
	uint8_t c;

	for (size_t i = 0; i < ARRAY_SIZE(hamsa_uart_chs); i++) {
		struct hamsa_uart_ch *ch = &hamsa_uart_chs[i];

		if (!device_is_ready(ch->dev)) {
			LOG_ERR("%s device not ready", ch->name);
			continue;
		}

		ring_buf_init(&ch->rb, sizeof(ch->buf), ch->buf);

		uart_irq_rx_disable(ch->dev);
		uart_irq_tx_disable(ch->dev);
		while (uart_fifo_read(ch->dev, &c, 1) > 0) {
		}

		uart_irq_callback_user_data_set(ch->dev, hamsa_uart_isr, ch);
		uart_irq_rx_enable(ch->dev);
		ch->ready = true;
	}

	return 0;
}

SYS_INIT(hamsa_uart_init, APPLICATION, CONFIG_APPLICATION_INIT_PRIORITY);

static struct hamsa_uart_ch *get_ch(const struct shell *shell, const char *arg)
{
	char *end;
	unsigned long idx = strtoul(arg, &end, 0);

	if (*end != '\0' || idx >= ARRAY_SIZE(hamsa_uart_chs)) {
		shell_error(shell, "Invalid channel %s, see 'hamsa_uart list'", arg);
		return NULL;
	}

	if (!hamsa_uart_chs[idx].ready) {
		shell_error(shell, "%s is not ready", hamsa_uart_chs[idx].name);
		return NULL;
	}

	return &hamsa_uart_chs[idx];
}

/* Write raw bytes to the shell transport (MMC console), retrying until all are queued */
static void shell_raw_write(const struct shell *shell, const uint8_t *data, size_t len)
{
	while (len > 0) {
		size_t cnt = 0;

		shell->iface->api->write(shell->iface, data, len, &cnt);
		if (cnt == 0) {
			k_msleep(1);
			continue;
		}
		data += cnt;
		len -= cnt;
	}
}

static const struct log_backend *get_uart_log_backend(void)
{
	for (int i = 0; i < log_backend_count_get(); i++) {
		const struct log_backend *backend = log_backend_get(i);

		if (!strcmp(backend->name, "log_backend_uart")) {
			return backend;
		}
	}

	return NULL;
}

static int cmd_hamsa_uart_list(const struct shell *shell, size_t argc, char **argv)
{
	shell_print(shell, "%-3s %-14s %-10s %-9s %-8s %-10s %s", "ch", "name", "device", "buffered",
		    "dropped", "rx_total", "tx_total");
	for (size_t i = 0; i < ARRAY_SIZE(hamsa_uart_chs); i++) {
		struct hamsa_uart_ch *ch = &hamsa_uart_chs[i];

		shell_print(shell, "%-3d %-14s %-10s %-9u %-8u %-10u %u", i, ch->name, ch->dev->name,
			    ch->ready ? (ring_buf_capacity_get(&ch->rb) -
					 ring_buf_space_get(&ch->rb)) :
					0,
			    ch->drop_cnt, ch->rx_total, ch->tx_total);
	}

	return 0;
}

/* Send text (args joined by spaces) plus CRLF, without trapping the console */
static int cmd_hamsa_uart_send(const struct shell *shell, size_t argc, char **argv)
{
	struct hamsa_uart_ch *ch = get_ch(shell, argv[1]);
	uint32_t sent = 0;

	if (!ch) {
		return -EINVAL;
	}

	for (size_t i = 2; i < argc; i++) {
		for (const char *p = argv[i]; *p; p++) {
			uart_poll_out(ch->dev, *p);
			sent++;
		}
		if (i + 1 < argc) {
			uart_poll_out(ch->dev, ' ');
			sent++;
		}
	}
	uart_poll_out(ch->dev, '\r');
	uart_poll_out(ch->dev, '\n');
	sent += 2;
	ch->tx_total += sent;

	shell_print(shell, "Sent %u bytes to %s", sent, ch->name);
	return 0;
}

static int cmd_hamsa_uart_dump(const struct shell *shell, size_t argc, char **argv)
{
	struct hamsa_uart_ch *ch = get_ch(shell, argv[1]);
	uint8_t buf[64];
	uint32_t len;

	if (!ch) {
		return -EINVAL;
	}

	shell_print(shell, "----- %s buffered data (dropped %u) -----", ch->name, ch->drop_cnt);
	while ((len = ring_buf_get(&ch->rb, buf, sizeof(buf))) > 0) {
		shell_raw_write(shell, buf, len);
	}
	shell_print(shell, "\r\n----- end -----");
	ch->drop_cnt = 0;

	return 0;
}

static int cmd_hamsa_uart_console(const struct shell *shell, size_t argc, char **argv)
{
	struct hamsa_uart_ch *ch = get_ch(shell, argv[1]);
	const struct log_backend *log_backend = get_uart_log_backend();
	bool log_was_active = false;
	uint8_t buf[64];
	bool exit = false;
	uint8_t esc_cnt = 0;
	uint32_t from_console = 0;
	uint32_t tx_start, rx_start;

	if (!ch) {
		return -EINVAL;
	}

	tx_start = ch->tx_total;
	rx_start = ch->rx_total;
	shell_print(shell, "Connected to %s (%s), type '+++' or Ctrl-] to exit", ch->name,
		    ch->dev->name);
	if (ch->drop_cnt) {
		shell_warn(shell, "%u bytes were dropped before connecting", ch->drop_cnt);
		ch->drop_cnt = 0;
	}

	/* Keep MMC logs from mixing into the ASIC console output */
	if (log_backend && log_backend_is_active(log_backend)) {
		log_was_active = true;
		log_backend_deactivate(log_backend);
	}

	while (!exit) {
		size_t in_cnt = 0;
		uint32_t out_cnt;

		/* MMC console -> ASIC */
		shell->iface->api->read(shell->iface, buf, sizeof(buf), &in_cnt);
		from_console += in_cnt;
		for (size_t i = 0; i < in_cnt; i++) {
			if (buf[i] == HAMSA_UART_ESCAPE_CHAR) {
				exit = true;
				break;
			}

			esc_cnt = (buf[i] == HAMSA_UART_ESCAPE_SEQ_CHAR) ? esc_cnt + 1 : 0;
			if (esc_cnt >= HAMSA_UART_ESCAPE_SEQ_LEN) {
				exit = true;
				break;
			}

			uart_poll_out(ch->dev, buf[i]);
			ch->tx_total++;
		}

		/* ASIC -> MMC console (also flushes the backlog on first pass) */
		out_cnt = ring_buf_get(&ch->rb, buf, sizeof(buf));
		if (out_cnt) {
			shell_raw_write(shell, buf, out_cnt);
		}

		if (!in_cnt && !out_cnt) {
			k_msleep(1);
		}
	}

	if (log_was_active) {
		log_backend_activate(log_backend, log_backend->cb->ctx);
	}

	shell_print(shell, "\r\nDisconnected from %s: console in %u, sent to ASIC %u, rx from ASIC %u",
		    ch->name, from_console, ch->tx_total - tx_start, ch->rx_total - rx_start);
	if (ch->drop_cnt) {
		shell_warn(shell, "%u bytes were dropped during the session", ch->drop_cnt);
		ch->drop_cnt = 0;
	}

	return 0;
}

SHELL_STATIC_SUBCMD_SET_CREATE(sub_hamsa_uart_cmds,
			       SHELL_CMD(list, NULL, "List HAMSA UART channels", cmd_hamsa_uart_list),
			       SHELL_CMD_ARG(console, NULL,
					     "Bridge MMC console to HAMSA UART, '+++' or Ctrl-] to exit: console <ch>",
					     cmd_hamsa_uart_console, 2, 0),
			       SHELL_CMD_ARG(send, NULL, "Send text + CRLF to HAMSA UART: send <ch> [text...]",
					     cmd_hamsa_uart_send, 2, SHELL_OPT_ARG_MAX),
			       SHELL_CMD_ARG(dump, NULL, "Print and clear buffered HAMSA UART data: dump <ch>",
					     cmd_hamsa_uart_dump, 2, 0),
			       SHELL_SUBCMD_SET_END);

SHELL_CMD_REGISTER(hamsa_uart, &sub_hamsa_uart_cmds, "HAMSA UART passthrough commands", NULL);
