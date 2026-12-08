#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/net_buf.h>
#include <zephyr/drivers/uart.h>
#include <zephyr/random/random.h>
#include <zephyr/sys/printk.h>
#include <string.h>

/* UART0 (USB OpenSDA na FRDM-KL25Z) */
#define UART_DEVICE_NODE DT_CHOSEN(zephyr_console)

#define LOOP_ITER_MAX_TX 3
#define MAX_TX_LEN 48
#define RX_CHUNK_LEN 32

/* Pool de buffers para os pacotes TX */
NET_BUF_POOL_DEFINE(tx_pool, LOOP_ITER_MAX_TX + 2, MAX_TX_LEN, 0, NULL);

K_FIFO_DEFINE(tx_queue);
static struct net_buf *tx_pending_buffer;
static uint8_t async_rx_buffer[2][RX_CHUNK_LEN];
static volatile uint8_t async_rx_buffer_idx;

static const struct device *const uart_dev = DEVICE_DT_GET(UART_DEVICE_NODE);

/* =========================================================================
 * Camada de Adaptação Async UART sobre Interrupção (para MCUs sem DMA UART)
 * Implementa: uart_callback_set, uart_tx, uart_rx_enable, uart_rx_disable
 * e os eventos UART_TX_DONE, UART_RX_RDY, UART_RX_BUF_REQUEST, UART_RX_DISABLED
 * ========================================================================= */
static uart_callback_t app_async_cb;
static void *app_async_user_data;

/* Estado TX assíncrono */
static const uint8_t *async_tx_buf;
static size_t async_tx_len;
static size_t async_tx_pos;
static volatile bool async_tx_busy;

/* Estado RX assíncrono */
static uint8_t *cur_rx_buf;
static size_t cur_rx_len;
static size_t cur_rx_offset;
static size_t cur_rx_read_pos;
static int32_t rx_timeout_ms;
static volatile bool async_rx_active;

static void rx_timeout_handler(struct k_timer *timer);
K_TIMER_DEFINE(async_rx_timer, rx_timeout_handler, NULL);

static void emit_rx_rdy(void)
{
	if (cur_rx_buf != NULL && cur_rx_offset > cur_rx_read_pos && app_async_cb != NULL) {
		struct uart_event evt = {
			.type = UART_RX_RDY,
			.data.rx = {
				.buf = cur_rx_buf,
				.offset = cur_rx_read_pos,
				.len = cur_rx_offset - cur_rx_read_pos,
			},
		};
		cur_rx_read_pos = cur_rx_offset;
		app_async_cb(uart_dev, &evt, app_async_user_data);
	}
}

static void rx_timeout_handler(struct k_timer *timer)
{
	unsigned int key = irq_lock();
	emit_rx_rdy();
	irq_unlock(key);
}

static void hw_uart_isr(const struct device *dev, void *user_data)
{
	if (!uart_irq_update(dev)) {
		return;
	}

	/* Tratamento de transmissão assíncrona (TX) */
	if (uart_irq_tx_ready(dev) && async_tx_busy) {
		if (async_tx_pos < async_tx_len) {
			int sent = uart_fifo_fill(dev, &async_tx_buf[async_tx_pos],
						  async_tx_len - async_tx_pos);
			async_tx_pos += sent;
		}
		if (async_tx_pos >= async_tx_len) {
			uart_irq_tx_disable(dev);
			async_tx_busy = false;
			if (app_async_cb != NULL) {
				struct uart_event evt = {
					.type = UART_TX_DONE,
					.data.tx = {
						.buf = async_tx_buf,
						.len = async_tx_len,
					},
				};
				app_async_cb(dev, &evt, app_async_user_data);
			}
		}
	}

	/* Tratamento de recepção assíncrona (RX) */
	if (uart_irq_rx_ready(dev)) {
		uint8_t c;
		while (uart_fifo_read(dev, &c, 1) == 1) {
			if (!async_rx_active || cur_rx_buf == NULL) {
				continue;
			}
			if (cur_rx_offset < cur_rx_len) {
				cur_rx_buf[cur_rx_offset++] = c;
				if (rx_timeout_ms > 0) {
					k_timer_start(&async_rx_timer, K_MSEC(rx_timeout_ms), K_NO_WAIT);
				}
			}
			/* Buffer cheio: notifica RX_RDY e solicita próximo buffer (ping-pong) */
			if (cur_rx_offset >= cur_rx_len) {
				k_timer_stop(&async_rx_timer);
				emit_rx_rdy();
				cur_rx_buf = NULL;
				if (app_async_cb != NULL) {
					struct uart_event req_evt = {
						.type = UART_RX_BUF_REQUEST,
					};
					app_async_cb(dev, &req_evt, app_async_user_data);
				}
			}
		}
	}
}

static int kl25z_async_callback_set(const struct device *dev, uart_callback_t cb, void *user_data)
{
	app_async_cb = cb;
	app_async_user_data = user_data;
	return uart_irq_callback_user_data_set(dev, hw_uart_isr, NULL);
}

static int kl25z_async_tx(const struct device *dev, const uint8_t *buf, size_t len)
{
	unsigned int key = irq_lock();
	if (async_tx_busy) {
		irq_unlock(key);
		return -EBUSY;
	}
	async_tx_buf = buf;
	async_tx_len = len;
	async_tx_pos = 0;
	async_tx_busy = true;
	uart_irq_tx_enable(dev);
	irq_unlock(key);
	return 0;
}

static int kl25z_async_rx_buf_rsp(uint8_t *buf, size_t len)
{
	cur_rx_buf = buf;
	cur_rx_len = len;
	cur_rx_offset = 0;
	cur_rx_read_pos = 0;
	return 0;
}

static int kl25z_async_rx_enable(const struct device *dev, uint8_t *buf, size_t len, int32_t timeout)
{
	unsigned int key = irq_lock();
	cur_rx_buf = buf;
	cur_rx_len = len;
	cur_rx_offset = 0;
	cur_rx_read_pos = 0;
	rx_timeout_ms = timeout;
	async_rx_active = true;
	uart_irq_rx_enable(dev);
	irq_unlock(key);
	return 0;
}

static int kl25z_async_rx_disable(const struct device *dev)
{
	unsigned int key = irq_lock();
	k_timer_stop(&async_rx_timer);
	emit_rx_rdy();
	async_rx_active = false;
	uart_irq_rx_disable(dev);
	cur_rx_buf = NULL;
	irq_unlock(key);

	if (app_async_cb != NULL) {
		struct uart_event evt = { .type = UART_RX_DISABLED };
		app_async_cb(dev, &evt, app_async_user_data);
	}
	return 0;
}

/* =========================================================================
 * Lógica da Aplicação Async API (idêntica ao exemplo oficial do Zephyr)
 * ========================================================================= */

static void print_rx_data(const uint8_t *data, size_t len)
{
	printk("\r\nUART callback: RX_RDY\r\n");
	printk("Data (HEX): ");
	for (size_t i = 0; i < len; i++) {
		printk("%02X ", data[i]);
	}
	printk("\r\nData (ASCII): ");
	for (size_t i = 0; i < len; i++) {
		char c = (data[i] >= 32 && data[i] <= 126) ? data[i] : '.';
		printk("%c", c);
	}
	printk("\r\n");
}

static void uart_callback(const struct device *dev, struct uart_event *evt, void *user_data)
{
	struct net_buf *buf;
	int rc;

	switch (evt->type) {
	case UART_TX_DONE:
		if (tx_pending_buffer != NULL) {
			net_buf_unref(tx_pending_buffer);
			tx_pending_buffer = NULL;
		}

		buf = k_fifo_get(&tx_queue, K_NO_WAIT);
		if (buf != NULL) {
			rc = kl25z_async_tx(dev, buf->data, buf->len);
			if (rc != 0) {
				net_buf_unref(buf);
			} else {
				tx_pending_buffer = buf;
			}
		}
		break;

	case UART_RX_BUF_REQUEST:
		rc = kl25z_async_rx_buf_rsp(async_rx_buffer[async_rx_buffer_idx],
					    sizeof(async_rx_buffer[0]));
		if (rc == 0) {
			async_rx_buffer_idx = async_rx_buffer_idx ? 0 : 1;
		}
		break;

	case UART_RX_RDY:
		print_rx_data(evt->data.rx.buf + evt->data.rx.offset, evt->data.rx.len);
		break;

	case UART_RX_BUF_RELEASED:
	case UART_RX_DISABLED:
		break;

	default:
		break;
	}
}

static void send_async_packet(const char *msg)
{
	struct net_buf *tx_buf = net_buf_alloc(&tx_pool, K_NO_WAIT);
	if (tx_buf == NULL) {
		return;
	}

	int tx_len = snprintk(tx_buf->data, net_buf_tailroom(tx_buf), "%s", msg);
	net_buf_add(tx_buf, tx_len);

	unsigned int key = irq_lock();
	if (tx_pending_buffer == NULL) {
		int rc = kl25z_async_tx(uart_dev, tx_buf->data, tx_buf->len);
		if (rc == 0) {
			tx_pending_buffer = tx_buf;
		} else {
			net_buf_unref(tx_buf);
		}
	} else {
		k_fifo_put(&tx_queue, tx_buf);
	}
	irq_unlock(key);
}

int main(void)
{
	bool rx_enabled = false;
	int loop_counter = 0;
	char msg_buf[MAX_TX_LEN];

	if (!device_is_ready(uart_dev)) {
		return 0;
	}

	int ret = kl25z_async_callback_set(uart_dev, uart_callback, (void *)uart_dev);
	if (ret < 0) {
		printk("Erro ao registrar callback async: %d\r\n", ret);
		return 0;
	}

	while (1) {
		printk("\r\nLoop %d:\r\n", loop_counter);
		printk("Sending %d packets\r\n", LOOP_ITER_MAX_TX);

		for (int i = 0; i < LOOP_ITER_MAX_TX; i++) {
			snprintk(msg_buf, sizeof(msg_buf), "Packet: %d\r\n", i);
			send_async_packet(msg_buf);
		}

		k_msleep(50);

		if (rx_enabled) {
			kl25z_async_rx_disable(uart_dev);
			rx_enabled = false;
			printk("RX is now disabled\r\n");
		} else {
			async_rx_buffer_idx = 1;
			ret = kl25z_async_rx_enable(uart_dev, async_rx_buffer[0], RX_CHUNK_LEN, 100);
			if (ret == 0) {
				rx_enabled = true;
				printk("RX is now enabled (type something in terminal!)\r\n");
			}
		}

		loop_counter++;
		k_sleep(K_SECONDS(5));
	}

	return 0;
}