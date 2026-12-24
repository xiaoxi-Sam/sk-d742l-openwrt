// Minimal DT machine for ZTE ZX279127S (SK-D742L)
//
// 最小轮询串口驱动（/dev/zxuart）：
// 这颗 SoC 的 UART 不是标准 PL011（PrimeCell ID 读 0，布局偏移 +4），
// amba-pl011 无法 probe。实测（U-Boot: md.l 0x94404000 40）：
//
//   0x00 = 0x01060000        状态/未知
//   0x04 = 最后发送的字节     写 TX 有效，读会回读自己 -> 自激
//   0x14 = FR                状态寄存器，0x100 位与“收到字符”同步
//   0x24 = IBRD = 13
//   0x28 = FBRD = 36          uartclk = 115200*16*(13+36/64) = 24,998,400 = 25MHz
//   0x30 = LCR_H = 0x70
//   0x34 = CR    = 0x301
//   0x38 = IFLS  = 0x12
//
// 接收必须“先看 FR 再读 DR”，否则读到的是自己刚写进去的回显。
#include <linux/of.h>
#include <linux/io.h>
#include <linux/delay.h>
#include <linux/miscdevice.h>
#include <linux/fs.h>
#include <linux/uaccess.h>
#include <linux/sched/signal.h>
#include <linux/minmax.h>
#include <linux/timer.h>
#include <linux/jiffies.h>
#include <asm/mach/arch.h>

#define ZX_UART_BASE	0x94404000
#define ZX_UART_DR	0x04
#define ZX_UART_FR	0x14
#define ZX_FR_RX	0x100		/* 数据就绪（标准 PL011 此处是 RI） */
#define ZX_REG_N	20	/* 0x00 .. 0x4C */

static void __iomem *zx_uart_base;
static u32 zx_last_tx;
static unsigned long zx_last_tx_j;

static u32 zx_snap[ZX_REG_N];
static struct timer_list zx_timer;
static int zx_ticks = 450;	/* 450 * 200ms = 90s 诊断窗口 */

static void zx_mon(struct timer_list *t)
{
	int i;
	u32 v;

	if (zx_ticks <= 0)
		return;
	zx_ticks--;

	for (i = 0; i < ZX_REG_N; i++) {
		v = readl(zx_uart_base + i * 4);
		if (v != zx_snap[i]) {
			pr_info("[zxmon] +%02x: %08x -> %08x\n",
				i * 4, zx_snap[i], v);
			zx_snap[i] = v;
		}
	}
	mod_timer(&zx_timer, jiffies + msecs_to_jiffies(200));
}

static ssize_t zxuart_write(struct file *f, const char __user *ubuf,
			    size_t n, loff_t *pos)
{
	char buf[64];
	size_t i, done = 0;

	while (done < n) {
		size_t chunk = min(n - done, sizeof(buf));

		if (copy_from_user(buf, ubuf + done, chunk))
			return -EFAULT;
		for (i = 0; i < chunk; i++) {
			writel(buf[i] & 0xff, zx_uart_base + ZX_UART_DR);
			zx_last_tx = buf[i] & 0xff;
			zx_last_tx_j = jiffies;
			udelay(120);
		}
		done += chunk;
	}
	return done;
}

/* 返回 0..255 表示一个字符，-1 表示暂时没有
 *
 * 实测（zxmon 抓到的）：
 *   0x14 = FR，在 0x90 与 0x190 之间跳，差 0x100，与“收到字符”时刻对齐
 *   0x04 = 写即发送，读会回读自己刚写的值（回环），不能无脑读
 * 所以：先看 FR 的 0x100 位，有数据再读，并把 r00/r04 原值打出来定案。
 */
static unsigned long zx_last_log;

static int zx_getc(void)
{
	u32 fr = readl(zx_uart_base + ZX_UART_FR);
	u32 v0, v4;

	if (!(fr & ZX_FR_RX))
		return -1;

	v0 = readl(zx_uart_base + 0x00);
	v4 = readl(zx_uart_base + ZX_UART_DR);

	if (time_after(jiffies, zx_last_log + HZ / 5)) {
		pr_info("[zxrx] fr=%08x r00=%08x r04=%08x\n", fr, v0, v4);
		zx_last_log = jiffies;
	}

	if ((v0 & 0xff) >= 0x20 && (v0 & 0xff) < 0x7f)
		return v0 & 0xff;
	if ((v4 & 0xff) >= 0x20 && (v4 & 0xff) < 0x7f)
		return v4 & 0xff;
	if ((v0 & 0xff) == 0x0d || (v0 & 0xff) == 0x0a)
		return v0 & 0xff;
	if ((v4 & 0xff) == 0x0d || (v4 & 0xff) == 0x0a)
		return v4 & 0xff;

	return -1;
}

static ssize_t zxuart_read(struct file *f, char __user *ubuf,
			   size_t n, loff_t *pos)
{
	int ch;
	int tries = 0;
	char c;

	if (!n)
		return 0;

	for (;;) {
		ch = zx_getc();
		if (ch >= 0) {
			c = (char)ch;
			if (copy_to_user(ubuf, &c, 1))
				return -EFAULT;
			return 1;
		}
		udelay(200);
		if (++tries > 2000) {
			tries = 0;
			cond_resched();
		}
		if (signal_pending(current))
			return -ERESTARTSYS;
	}
}

static const struct file_operations zxuart_fops = {
	.owner	= THIS_MODULE,
	.read	= zxuart_read,
	.write	= zxuart_write,
};

static struct miscdevice zxuart_misc = {
	.minor	= 200,
	.name	= "zxuart",
	.fops	= &zxuart_fops,
	.mode	= 0600,
};

static int __init zxuart_init(void)
{
	int ret, i;

	zx_uart_base = ioremap(ZX_UART_BASE, 0x1000);
	if (!zx_uart_base)
		return -ENOMEM;

	for (i = 0; i < ZX_REG_N; i++)
		zx_snap[i] = readl(zx_uart_base + i * 4);

	timer_setup(&zx_timer, zx_mon, 0);
	mod_timer(&zx_timer, jiffies + msecs_to_jiffies(200));

	ret = misc_register(&zxuart_misc);
	if (ret)
		iounmap(zx_uart_base);
	else
		pr_info("[zxuart] polled uart registered as /dev/zxuart (10:200)\n");

	return ret;
}
device_initcall(zxuart_init);

static const char *const zx_dt_compat[] __initconst = {
	"zte,zx279127s",
	NULL,
};

DT_MACHINE_START(ZX279127S, "ZTE ZX279127S")
	.dt_compat	= zx_dt_compat,
	.l2c_aux_val	= 0,
	.l2c_aux_mask	= ~0,
MACHINE_END
