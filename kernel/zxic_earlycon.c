/*
 * ZXIC ZX279127S 早期控制台（earlycon）
 *
 * 这颗 SoC 的 UART 寄存器相对标准 PL011 整体 +4 字节：
 *   发送数据寄存器 = base + 0x04
 * 状态寄存器位置与 PL011 不一致，不能用 FR 轮询，
 * 因此每次发送后做忙等，等待移位完成（115200bps 约 87us/字节）。
 */
#include <linux/kernel.h>
#include <linux/console.h>
#include <linux/init.h>
#include <linux/serial_core.h>
#include <linux/io.h>

static inline void zxic_delay(void)
{
	int i;
	for (i = 0; i < 200000; i++)
		barrier();
}

static void zxic_putc(struct uart_port *port, unsigned char c)
{
	zxic_delay();
	writel(c & 0xff, port->membase);
	zxic_delay();
}

static void zxic_write(struct console *con, const char *s, unsigned int n)
{
	struct earlycon_device *dev = con->data;
	uart_console_write(&dev->port, s, n, zxic_putc);
}

static int __init zxic_early_setup(struct earlycon_device *device, const char *opt)
{
	if (!device->port.membase)
		return -ENODEV;
	device->con->write = zxic_write;
	return 0;
}

EARLYCON_DECLARE(zxic, zxic_early_setup);
