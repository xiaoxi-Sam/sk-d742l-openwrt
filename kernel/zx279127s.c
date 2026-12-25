// Minimal DT machine for ZTE ZX279127S (SK-D742L)
//
// 最小轮询串口驱动（/dev/zxuart）：
// 这颗 SoC 的 UART 不是标准 PL011（PrimeCell ID 读 0，布局偏移 +4），
// amba-pl011 无法 probe。实测（U-Boot: md.l 0x94404000 40）：
//
//   0x00 = 0x01060000        状态/未知
//   0x04 = 收发共用数据寄存器  写=发送，外部数据到达也落这里；写 0 清不掉
//   0x24 = IBRD = 13
//   0x28 = FBRD = 36          uartclk = 115200*16*(13+36/64) = 24,998,400 = 25MHz
//   0x30 = LCR_H = 0x70
//   0x34 = CR    = 0x301
//   0x38 = IFLS  = 0x12
//
// 接收判据（2026-12-25 六轮迭代定案，见 docs/boot-log-stage9.md）：
//   0x04 清不掉，writel(0) 被硬件忽略，读回仍是上一个字节；
//   唯一可靠判据是“值是否变化”，再叠 60ms 门限抑制残留字节。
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
#define ZX_REG_N	20	/* 0x00 .. 0x4C */

static void __iomem *zx_uart_base;
static u32 zx_last_tx;
static unsigned long zx_last_tx_j;
/* 最后一次与 0x04 交互的字节，用作“值变化”判据 */
static u32 zx_seen = 0xFFFFFFFF;
/* 上一次承认输入的时刻，用于抑制残留字节被连续快读 */
static unsigned long zx_last_j;

static u32 zx_snap[ZX_REG_N];
static struct timer_list zx_timer;
static int zx_ticks = 0;	/* 关闭寄存器监控：它会污染 TX，导致假接收 */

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
 * 实测定案（2026-12-25 上板，注入 a/b/c/d/CR 验证）：
 *   0x04 = 收发共用的数据寄存器。写=发送；外部数据到达也写进这个单元。
 *          读它会读回自己刚写的字符。
 *   0x14 = FR。全程恒为 0x90，注入字符时 0x100 位从未置位 ——
 *          它是 TX 忙标志，不是 RX 就绪。uimg11 观察到的 0x90<->0x190
 *          跳变是 shell 自己回显造成的假象，不能用来判接收。
 *
 * 关键：0x04 清不掉。writel(0) 被硬件当无效写忽略，读回仍是上一个字节，
 * 于是“读到就回显”会形成 '0'（U-Boot 残留 0x30）无限刷屏，把真实输入淹没
 * （uimg13 上板实测：注入 abcd+CR，行缓冲得到 160 个 '0'）。
 * 唯一可靠的判据是“值是否变化”：zx_seen 记录最后一次读到的 0x04 值，写操作不参与，
 * 读到的值与之不同才认作新字符。代价是连续相同字符（如 "ll"）会丢一个。
 */
static int zx_getc(void)
{
	u32 v = readl(zx_uart_base + ZX_UART_DR);

	if (!(v & 0xff))
		return -1;
	if (v == zx_seen)
		return -1;	/* 与上次相同 = 旧残留，不是新输入 */

	zx_seen = v;

	/*
	 * 抢 autoboot 的空格和 XMODEM 控制字节会留在接收侧，内核起来后
	 * 被“连续快读”弹出。真实输入（人工/脚本）间隔都在 60ms 以上，
	 * 所以 60ms 内的第二次变化一律当残留丢弃。
	 */
	if (time_before(jiffies, zx_last_j + msecs_to_jiffies(60)))
		return -1;
	zx_last_j = jiffies;

	return v & 0xff;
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

	/* 清掉开机残留在接收侧的字节：连续读直到两次结果相同 */
	{
		u32 a, b;
		int k;

		for (k = 0; k < 128; k++) {
			a = readl(zx_uart_base + ZX_UART_DR);
			b = readl(zx_uart_base + ZX_UART_DR);
			if (a == b) {
				zx_seen = a;
				break;
			}
			zx_seen = b;
		}
		zx_last_j = jiffies;
	}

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
