# 阶段 9：串口控制台打通（六轮迭代与最终判据）

日期：2026-12-25
硬件：创维 SK-D742L / ZXIC ZX279127S（Cortex-A9 单核 1GHz，512MB DDR3）
内核：mainline 6.6.0，内嵌 initramfs，`/init` 为 freestanding shell

这一阶段要解决的是**内核态怎么读到串口键盘输入**。结论先放在最前面：

> `0x04` 是收发共用的数据寄存器，而且**清不掉**。`writel(0)` 会被硬件当无效写忽略，
> 读回值仍是上一个字节。因此唯一可靠的接收判据是**值是否发生变化**，
> 再叠加 60ms 门限抑制残留字节。不需要、也不存在可靠的 RX 就绪位。

---

## 1. 寄存器事实（实测，可直接复现）

基址 `0x94404000`，全部结论来自上板注入字符 + 寄存器快照。

| 偏移 | 值 | 说明 |
|---|---|---|
| `0x00` | `0x01060000` | 全程不变 |
| **`0x04`** | 随输入变化 | **收发共用数据寄存器**。写=发送；外部数据到达也落在这个单元 |
| `0x10` | `0x08` | 不变 |
| **`0x14`** | **恒 `0x90`** | 早期误判为 FR/状态寄存器 |
| `0x24` / `0x28` | `13` / `36` | IBRD / FBRD → `uartclk = 115200×16×(13+36/64) = 24,998,400 = 25MHz` |
| `0x30` | LCR_H `0x70` | |
| `0x34` | CR `0x301` | |
| `0x38` | IFLS `0x12` | |
| `0xFE0` 起 | 全 0 | PrimeCell ID 缺失 → `amba-pl011` 永远 probe 不上 |

复现输入检测：

```
# 在 U-Boot 里读数据寄存器残留
md.l 0x94404004 1
94404004: 00000030      <- U-Boot 最后打印的字符 '0'
```

向设备注入 `a b c d CR`，`0x04` 依次变成 `0x61 / 0x62 / 0x63 / 0x64 / 0x0d`，一个不差；
同一时刻 `0x14` 没有任何变化。

---

## 2. 六轮迭代，五次否证

### uimg10：能收，但会自激
`zx_getc()` 读 `0x04`，非 0 即当输入返回。结果：提示符后刷出 `xxxx`（shell 回显自己写入的字符，
又被自己读到）。失败。

### uimg11：寄存器扫描，误判 `0x14`
加 200ms 定时器扫 `0x94404000~0x9440404C` 共 20 个寄存器，变化即 `printk`。
观察到 `+14: 0x90 ↔ 0x190`（差 `0x100`），误以为 `0x100` 是 RX 就绪位。
事后查明：这是 `[zxmon]` 这行文本自己打印造成的，`0x100` 是 **TX 忙**。

### uimg12：`FR & 0x100` 门控 —— 否证
按 `0x14` 的 `0x100` 位门控接收。上板注入 `a b c d CR`，`0x14` 一次都没置位（全程 `0x90`），
而 `0x04` 精确跟随输入变化。**结论：`0x14` 不能用来判接收。**

### uimg13：读后写 0 消费 —— 否证
改成"读到 `0x04` 非 0 就取走，然后 `writel(0, 0x04)` 清空"，发送侧末尾也清一次。
上板结果：内核正常到 `zx279127s #`，但提示符后面刷出一长串 `'0'`（160+ 个）。
原因：写 0 被硬件忽略，`0x04` 仍是 `0x30`，下一轮又读到 `0x30` → `'0'` → 回显 → 自激。

实测日志：

```
  unknown: 000000000000000000000000000000000000...
zx279127s # 000000000000000000000000000000000000...
```

### uimg14：值变化判据 —— 自激打断，但有噪声
`zx_seen` 记录上一次的字节，读到相同值就丢弃。自激立刻消失：

```
uimg13:  zx279127s # 0000000000000000000...（无限）
uimg14:  zx279127s # 0                    （只一个）
```

但注入 `a b c d CR` 得到 `0a0b c-d` —— 字符全收到了，每个字符后却多一个杂字。
原因：`zxuart_write()` 里也更新了 `zx_seen`，而 `0x04` 的读值始终是"RX 侧最后收到的字节"、
不受写操作影响，于是错位。

### uimg15：关闭逐字符回显 —— 输出干净，仍有残留
去掉 `zx_seen` 的写路径更新，shell 不再逐字符回显（改为回车时整行回放 `> help`）。
启动输出彻底干净：

```
zx279127s #          <- 零杂字
```

但注入 `help` 得到 `> h0e l-p`。`h` `e` `l` `p` 都在，夹了 `0`、空格、`-`。
这些是**历史残留**：抢 autoboot 时连发了约 2300 个空格，XMODEM 期间还有控制字节，
都积在接收侧，被连续快读弹出。

### uimg16：60ms 门限 + 开机清残留 —— 打通
两条改动：

1. 启动时连续读 `0x04` 直到两次结果相同，把残留值当基线；
2. `zx_getc()` 里，距上次承认输入不足 60ms 的变化一律丢弃（真实输入间隔都在 60ms 以上）。

上板结果（`uart30.log`）：

```
[init] ===================================
[init] ZX279127S user space alive, PID 1
[init] freestanding shell, no libc, no NEON
[init] type 'help' for commands
[init] ===================================
zx279127s #
```

注入 `help`：

```
  > help
  help    - this list
  info    - board summary
  ticks   - print 10 counter lines
  dev     - show /dev entries used
  reboot  - warm reboot
  clear   - clear screen
zx279127s #
```

注入 `info`：

```
  > info
  board   : Skyworth SK-D742L / ZXIC ZX279127S
  cpu     : ARMv7 Cortex-A9 single core
  memory  : 512 MiB DDR3 @ 0x40000000
  uart    : polled drv DR@0x94404004, 115200 8N1
  kernel  : mainline 6.6 + built-in initramfs
  libc    : none (freestanding, no NEON/VFP)
zx279127s #
```

---

## 3. 最终驱动实现要点

`kernel/zx279127s.c` 里与接收相关的全部逻辑：

```c
static u32 zx_seen = 0xFFFFFFFF;   /* 上一次读到的 0x04 值 */
static unsigned long zx_last_j;    /* 上一次承认输入的时刻 */

static int zx_getc(void)
{
	u32 v = readl(zx_uart_base + ZX_UART_DR);

	if (!(v & 0xff))
		return -1;
	if (v == zx_seen)
		return -1;                 /* 与上次相同 = 旧残留 */

	zx_seen = v;

	/* 残留字节会被连续快读弹出，真实输入间隔都 >60ms */
	if (time_before(jiffies, zx_last_j + msecs_to_jiffies(60)))
		return -1;
	zx_last_j = jiffies;

	return v & 0xff;
}
```

初始化时清残留：

```c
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
```

**注意：写路径不要碰 `zx_seen`。** 写入不改变 `0x04` 的读值，若在写时同步 `zx_seen`
就会与真实 RX 值错位，每个字符后多出一个杂字（uimg14 的教训）。

---

## 4. 用户态设计

`kernel/initramfs/zxsh.c`，2996 字节，EXEC 非 PIE，零 VFP/SIMD 属性。

- 不用 libc，自己 `svc #0` 实现 `read/write/open/mount/mknod/reboot/sync/dup2`；
- **不能碰整数除法**（A9 无硬件 idiv，会拉进 `__aeabi_idivmod`），`putnum()` 用 10 的幂表；
- **不做逐字符回显**：回显要写 `0x04`，会与 RX 侧值变化打架；
  改为回车时整行回放一次（`  > help`），既看得到输入又不干扰接收；
- 命令：`help` / `info` / `ticks` / `dev` / `reboot` / `clear`。

---

## 5. 镜像

| 文件 | 大小 | SHA256（前 16） | 结果 |
|---|---|---|---|
| `uimg12.bin` | 4,479,736 | `838869adec17c4d1` | FR 门控，收不到 |
| `uimg13.bin` | 4,480,000 | `345b823403495ef1` | 写 0 消费，自激刷 `'0'` |
| `uimg14.bin` | 4,480,544 | `f87fbc114ad44566` | 值变化，abcd 收全但有杂字 |
| `uimg15.bin` | 4,480,680 | `6ab963428f00df5a` | 关回显，输出干净但残留杂字 |
| **`uimg16.bin`** | **4,481,096** | **`d096b839a016ce16`** | **交互打通，`help`/`info` 正常** |

启动方式（U-Boot，无 `bootz` / 无 `go`，只能 legacy `bootm`）：

```
setenv bootargs earlycon=zxic,0x94404004 ignore_loglevel keep_bootcon
# XMODEM 分三段传入 0x46ff0000 / 0x471d8000 / 0x473c0000
cp.b 0x5f72a540 0x47500000 0x799d
md.l 0x47500000 1                 # 应显示 edfe0dd0
bootm 0x46ff0000 - 0x47500000
```

`bootdelay` 已永久改为 5（`saveenv` 写入 env 区 `0x180000`），上电后一次即可抢到提示符。

---

## 6. 仍未解决

- `GIC: PPI11 is secure or misconfigured`（tick 稳定，暂不影响单核调度）；
- `ttyAMA0` 不存在，`/dev/console` 打不开（`Warning: unable to open an initial console.`）；
- rootfs 方案未定（全内存 initramfs / NAND 原厂 squashfs / 自建 OpenWrt rootfs）；
- **从未写过 NAND**，`mtd write kernel1` 与回滚方案未定；
- NAND / 以太网 / PON 驱动均为私有 IP，mainline 无驱动，需逆向或等社区。
