# UART 寄存器 +4 偏移的发现过程

这台光猫的核心障碍：内核能跳转执行、代码确实在跑，但串口**一个字符都没有**。

## 1. 先证明"代码真的在跑"

用自编的 ARM 汇编探针（链接到 `0x46ff0000`，外面包一层 legacy uImage 头，用 `bootm` 启动）做对照实验：

| 探针 | 行为 | 结果 |
|---|---|---|
| `hello4.bin` | 关中断 + 写 WDT + 死循环写 Z | 60 秒内无复位、无输出 |
| `hello5.bin` | 关中断 + 写 UART + `bx 0` | **0.5 秒内板子重新打印 `Boot SPI NAND`** |
| `hello6.bin` | 加 160µs 延时 + `bx 0` | 3 个回合全部 `Starting kernel ...` → 0.5s → `Boot SPI NAND` |

三条一致：**跳转后 CPU 确实在执行我们的指令**，`bx 0` 立即复位 SoC。
所以"静默"不是执行链的问题，而是 UART 写错了地方。

## 2. 用 U-Boot 自己探测地址

U-Boot 有 `mw.l`，直接往候选地址写字符看反应（注意：不能断电，就在提示符上试）：

```
=> mw.l 0x94404000 0x41      <- 无输出
=> mw.l 0x94405000 0x42      <- 无输出
=> mw.l 0x94400000 0x43      <- 无输出
=> mw.l 0x94404018 0x44      <- 无输出
=> mw.l 0x94404004 0x45      <- 打印 E   ✅
```

连发 A/B/C 全部原样出现。再读控制寄存器佐证：

```
=> md.l 0x94404034 1
94404034: 00000301
```

`0x00000301` = `UARTEN | TXE | RXE`，正是 PL011 的 UARTCR，而标准位置是 `+0x30`。

**结论：该 SoC 的 PL011 寄存器映射整体 +4 字节。**

```
标准 PL011         本 SoC
UARTDR  +0x00   ->  +0x04
UARTCR  +0x30   ->  +0x34
```

## 3. 验证自编代码能打印

- `hello7.bin`：写 `0x94404004`，字符间隔 40000 次忙等 → 打出 `Z292-EL-K`（**丢字**，说明延时不足）
- `hello8.bin`：间隔 300000 次忙等（≈1ms）→ 打出完整的 `ZX279127S UART OK`

**两个必须记住的点**：

1. 字符之间要留 ≈1ms 忙等，否则相邻字符互相覆盖
2. 写完最后一个字符不能立刻复位，移位寄存器需要 87µs，否则末尾字符被掐掉

## 4. 迁移到内核

三处改动：

- `arch/arm/include/debug/vexpress.S`：`addruart` 返回物理 `0x94404004`、虚拟 `0xf5109004`，
  `senduart` 用 `str`，`waituartcts` 空，`waituarttxrdy`/`busyuart` 用忙等
- `drivers/tty/serial/zxic_earlycon.c`：新增 earlycon，`writel` 到 `port->membase`，每字符忙等
- 启动参数：`earlycon=zxic,0x94404004`

## 5. 踩过的两个坑

**坑一：`CONFIG_CMDLINE` 被 U-Boot 的 `bootargs` 覆盖**

内核 `.config` 里写了 `CONFIG_CMDLINE="earlycon=zxic,..."`，但 U-Boot 自带
`bootargs=console=ttyAMA0,115200n8 rdinit=/sbin/init mem=512M ...`，
`CONFIG_CMDLINE_FROM_BOOTLOADER=y` 时会**忽略内核自己的 cmdline**，
于是 earlycon 根本没初始化。修法：在 U-Boot 里 `setenv bootargs` 显式指定。

**坑二：`debug_ll` 的物理地址当虚拟地址用，直接 kernel BUG**

`addruart` 一开始 phys/virt 都返回 `0x94404004`，内核启动时 `debug_ll_io_init()`
试图把物理 `0x94404000` 映射到虚拟 `0x94404000`——这个地址不在 vmalloc 区：

```
BUG: mapping for 0x94404000 at 0x94404000 out of vmalloc space
kernel BUG at arch/arm/mm/mmu.c:756!
```

正确做法是像标准 pl011 宏那样物理、虚拟分开返回（`addruart` 的 `rp` 与 `rv`）。
本仓库 `kernel/vexpress.S` 用的是 `rv = 0xf5109004`。

## 6. 6.6 的 DEBUG_LL 宏契约

必须提供 `addruart` / `senduart` / `waituartcts` / `waituarttxrdy` / `busyuart`。
旧名字 `waituart` 在 6.6 里**不存在**，会报 `bad instruction`；
另注意汇编里是 `subs` 不是 `.subs`。