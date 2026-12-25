/* freestanding init for ZX279127S - no libc, no VFP/NEON, raw syscalls */
typedef unsigned int u32;

static inline int syscall3(int nr, int a, int b, int c)
{
	register int r0 __asm__("r0") = a;
	register int r1 __asm__("r1") = b;
	register int r2 __asm__("r2") = c;
	register int r7 __asm__("r7") = nr;
	__asm__ __volatile__("svc #0" : "+r"(r0) : "r"(r1), "r"(r2), "r"(r7) : "memory");
	return r0;
}

static inline int syscall5(int nr, int a, int b, int c, int d, int e)
{
	register int r0 __asm__("r0") = a;
	register int r1 __asm__("r1") = b;
	register int r2 __asm__("r2") = c;
	register int r3 __asm__("r3") = d;
	register int r4 __asm__("r4") = e;
	register int r7 __asm__("r7") = nr;
	__asm__ __volatile__("svc #0" : "+r"(r0) : "r"(r1), "r"(r2), "r"(r3), "r"(r4), "r"(r7) : "memory");
	return r0;
}

#define NR_exit   1
#define NR_read   3
#define NR_write  4
#define NR_open   5
#define NR_dup2   63
#define NR_mknod  14
#define NR_mount  21
#define NR_reboot 88
#define NR_sync   36

static int fd = -1;

static int slen(const char *s)
{
	int n = 0;
	while (s[n])
		n++;
	return n;
}

static void outs(const char *s)
{
	if (fd >= 0)
		syscall3(NR_write, fd, (int)s, slen(s));
}

static int scmp(const char *a, const char *b)
{
	while (*a && *a == *b) {
		a++;
		b++;
	}
	return (unsigned char)*a - (unsigned char)*b;
}

static void putnum(int v)
{
	/* no division: walk a table of powers of ten (Cortex-A9 has no hw idiv) */
	static const int pow10[] = { 1000000000, 100000000, 10000000, 1000000,
				     100000, 10000, 1000, 100, 10, 1 };
	char b[12];
	int i = 0, k = 0, started = 0;

	if (v < 0) {
		outs("-");
		v = -v;
	}
	if (v == 0) {
		outs("0");
		return;
	}
	for (k = 0; k < 10; k++) {
		int d = 0;
		while (v >= pow10[k]) {
			v -= pow10[k];
			d++;
		}
		if (d || started) {
			b[i++] = (char)('0' + d);
			started = 1;
		}
	}
	for (k = 0; k < i; k++)
		if (fd >= 0)
			syscall3(NR_write, fd, (int)&b[k], 1);
}

static void prompt(void)
{
	outs("\r\nzx279127s # ");
}

static void do_help(void)
{
	outs("\r\n  help    - this list");
	outs("\r\n  info    - board summary");
	outs("\r\n  ticks   - print 10 counter lines");
	outs("\r\n  dev     - show /dev entries used");
	outs("\r\n  reboot  - warm reboot");
	outs("\r\n  clear   - clear screen");
}

static void do_info(void)
{
	outs("\r\n  board   : Skyworth SK-D742L / ZXIC ZX279127S");
	outs("\r\n  cpu     : ARMv7 Cortex-A9 single core");
	outs("\r\n  memory  : 512 MiB DDR3 @ 0x40000000");
	outs("\r\n  uart    : polled drv DR@0x94404004, 115200 8N1");
	outs("\r\n  kernel  : mainline 6.6 + built-in initramfs");
	outs("\r\n  libc    : none (freestanding, no NEON/VFP)");
}

static void run(char *line)
{
	while (*line == ' ')
		line++;
	if (!scmp(line, "help")) {
		do_help();
	} else if (!scmp(line, "info")) {
		do_info();
	} else if (!scmp(line, "ticks")) {
		int i;
		for (i = 1; i <= 10; i++) {
			outs("\r\n  alive ");
			putnum(i);
		}
	} else if (!scmp(line, "dev")) {
		outs("\r\n  using /dev/zxuart (char 10:200)");
		outs("\r\n  fd = ");
		putnum(fd);
	} else if (!scmp(line, "clear")) {
		outs("\033[2J\033[H");
	} else if (!scmp(line, "reboot")) {
		outs("\r\n  rebooting...");
		syscall3(NR_sync, 0, 0, 0);
		syscall3(NR_reboot, 0xfee1dead, 672274793, 0x01234567);
		outs("\r\n  reboot not supported by this kernel");
	} else if (*line) {
		outs("\r\n  unknown: ");
		outs(line);
	}
}

/* mount devtmpfs so the kernel creates /dev/zxuart by itself */
static void setup_dev(void)
{
	/* try devtmpfs first */
	if (syscall5(NR_mount, (int)"devtmpfs", (int)"/dev", (int)"devtmpfs", 0, 0) == 0)
		return;
	/* fallback: create node manually, dev encoding major=10 minor=200 */
	syscall3(NR_mknod, (int)"/dev/zxuart", 020600, (10 << 8) | 200);
}

void _start(void)
{
	char line[128];
	int len = 0;
	char c;
	int r;

	setup_dev();

	fd = syscall3(NR_open, (int)"/dev/zxuart", 2, 0);
	if (fd < 0) {
		/* last resort: talk through kmsg so we can see something */
		syscall3(NR_mknod, (int)"/dev/kmsg", 020600, (1 << 8) | 11);
		fd = syscall3(NR_open, (int)"/dev/kmsg", 1, 0);
	}
	if (fd < 0)
		fd = 1;

	syscall3(NR_dup2, fd, 0, 0);
	syscall3(NR_dup2, fd, 1, 0);
	syscall3(NR_dup2, fd, 2, 0);

	outs("\r\n\r\n[init] ===================================");
	outs("\r\n[init] ZX279127S user space alive, PID 1");
	outs("\r\n[init] freestanding shell, no libc, no NEON");
	outs("\r\n[init] type 'help' for commands");
	outs("\r\n[init] ===================================");
	prompt();

	for (;;) {
		r = syscall3(NR_read, fd, (int)&c, 1);
		if (r != 1)
			continue;

		if (c == '\r' || c == '\n') {
			line[len] = 0;
			/* 不做逐字符回显（回显会写 0x04，与 RX 侧值变化打架产生杂字），
			 * 改为回车时整行回放一次，既能看到输入又不干扰接收。 */
			outs("\r\n  > ");
			outs(line);
			run(line);
			len = 0;
			prompt();
		} else if (c == 0x7f || c == 0x08) {
			if (len > 0)
				len--;		/* 无逐字符回显，退格静默 */
		} else if (c >= 0x20 && len < 127) {
			line[len++] = c;
		}
	}
}
