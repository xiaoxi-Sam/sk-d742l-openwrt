# SK-D742L (ZXIC ZX279127S) — Mainline Linux bring-up

**中文** | [English](README.en.md)

创维 **SK-D742L** 光猫（SoC：中兴微 **ZX279127S**，Cortex-A9 1GHz / 512MB DDR3 @0x40000000 / 256MB SPI NAND）的 **mainline Linux / OpenWrt 移植记录**。

这不是一份"成品固件"，而是一份**可复现的移植过程 + 工具链 + 逆向后的事实清单**。
写这个仓库的唯一目的：让下一个拿到 ZX279127S / ZX279128R 设备的人，不用从 UART 为什么没输出开始重新踩坑。

> 现状：**mainline Linux 6.6 已能在这颗 SoC 上启动，内置 initramfs 跑起 PID 1，串口双向控制台可用**
> （键盘输入 → 行缓冲 → 命令分发 → 输出，`help` / `info` / `ticks` 实测正常，零杂字）。
> 接收判据是"`0x04` 的值发生变化"：它是收发共用数据寄存器，写 0 清不掉，只能靠记住上一次字节做边沿检测，
> 并叠加 60ms 门限抑制残留字节。
> 未完成：NAND / 以太网 / PON 驱动 —— 这三块是私有 IP，mainline 无驱动，需要逆向。

---

## 为什么这个仓库存在

OpenWrt 官方论坛对 ZX279128R/S 这一代（Cortex-A9）的结论是"SoC isn't supported"
（[例 1](https://forum.openwrt.org/t/support-for-zx279128s/196946)、[例 2](https://forum.openwrt.org/t/why-do-affordable-wi-fi-6-routers-like-the-zte-zxhn-e1600-and-h3601-not-support-openwrt/195814/3)）。

而 ZX279133（双核 A53，如创维 SK-D840N / 中兴 F7005MV3）之所以有人几天就能刷 OpenWrt，
是因为**那一代原厂固件本身就是基于 OpenWrt 的**，社区项目只是改启动参数 + 换 rootfs。
两代芯片支持情况完全断层，不能照抄。

所以我们只能用 mainline 从零建 BSP。以下是已经踩通的部分。

---

## 硬件事实

| 项目 | 值 |
|---|---|
| 型号 | 创维 SK-D742L，固件版本 V2.0.0 |
| SoC | ZXIC ZX279127S，ARMv7 Cortex-A9 单核 1GHz（CPUID `414fc091`） |
| 内存 | 512MB DDR3，物理基址 `0x40000000` |
| 存储 | 256MB SPI NAND（GigaDevice/ESMT，ID `c8 92 c8`），block 128KB / page 2048 / OOB 64 |
| 串口 | 115200 8N1，UART 基址 `0x94404000`，**寄存器整体 +4 字节偏移** |
| 以太网 | PC 侧固定 `192.168.1.200/24`，设备 `192.168.1.1` |

### 串口接线

三线交叉，不接 VCC：

```
USB-TTL TX  ->  主板 RX
USB-TTL RX  ->  主板 TX
GND         ->  GND
```

### 分区表（SPI NAND）

| 分区 | 起始 | 大小 |
|---|---|---|
| boot | 0x0000000 | 0x200000 |
| kernel0 | 0x0200000 | 0x2000000 |
| kernel1 | 0x02200000 | 0x2000000 |
| others | 0x04200000 | 0x600000 |
| parameter | 0x04800000 | 0x400000 |
| usercfg | 0x04C00000 | 0x800000 |
| middleware | 0x05400000 | 0x400000 |
| wlan | 0x05800000 | — |
| phoneapp0/1 | 0x05C00000 / 0x05E00000 | — |
| osgi0 | 0x06000000 | 0x1E00000 |
| osgi1 | 0x07E00000 | 0x1E00000 |
| plugin_data | 0x09C00000 | 0x6000000 |
| awifi | 0x0FC00000 | — |

**没有空闲的 kernel2 分区**，所以 ZX279133 那套"借 kernel2 起 initramfs"的玩法这里用不了。

---

## 核心发现：UART 寄存器 +4 偏移

这是整个项目最关键的一条，也是内核一直黑屏的真正原因。

该 SoC 的 PL011 兼容 UART，**所有寄存器相对标准位置整体 +4 字节**：

```
标准 PL011         本 SoC
UARTDR  +0x00   ->  +0x04   <- 数据寄存器写这里
UARTCR  +0x30   ->  +0x34   <- 实测 = 0x00000301 (UARTEN|TXE|RXE)
```

在 U-Boot 下用 `mw.l` 逐个地址探测即可复现：

```
=> mw.l 0x94404000 0x41     <- 无输出
=> mw.l 0x94404018 0x44     <- 无输出
=> mw.l 0x94404004 0x45     <- 打印 E   ✅
=> md.l 0x94404034 1
94404034: 00000301          <- 正是 UARTCR
```

细节见 [`docs/uart-offset.md`](docs/uart-offset.md)。

**衍生注意点**：字符之间必须留 ≈1ms 忙等，否则相邻字符互相覆盖（实测会丢字成 `Z292-EL-K`）。

---

## 已打通的部分

1. **U-Boot 修复**：环境变量被重置成 `bootcmd=bootm 0x200000`（缺 NAND 读内核），
   导致 `Wrong Image Format for bootm command` 无限复位。修复：`setenv bootcmd zxboot` + `saveenv`。
2. **mainline 内核启动**：v6.6 + 自建 `mach-versatile` machine desc（`.dt_compat = {"zte,zx279127s"}`），
   串口已能打印：
   ```
   Booting Linux on physical CPU 0x0
   Linux version 6.6.0-dirty
   CPU: ARMv7 Processor [414fc091] revision 1 (ARMv7)
   OF: fdt: Machine model: ZTE ZX279127S
   earlycon: zxic0 at MMIO 0x94404004
   printk: bootconsole [zxic0] enabled
   OF: reserved mem: pon_rsvmem
   cma: Reserved 16 MiB
   ```
3. **设备树传递**：U-Boot 用 legacy 镜像路径 `bootm` 时不会自动放 DTB 进 r2，
   必须显式传；且直接传 U-Boot 自己的 `fdtcontroladdr` 会触发 U-Boot 内部 `data abort`
   （`ft_board_setup` 之后的 fixup 阶段）。可用做法：`cp.b` 复制到独立地址后再传。
4. **串口上传工具链**：XMODEM-1K（1024 字节块）+ 断点续传，实测稳定 7 KB/s，4.5MB 镜像约 11 分钟。
5. **用户态 `/init`**：内嵌 initramfs + 3KB freestanding 程序，作为 PID 1 稳定运行。
   **glibc 静态程序在这颗 A9 上会被 SIGILL 杀死**（`Tag_Advanced_SIMD_arch: NEONv1`），
   必须 `-nostdlib -mgeneral-regs-only -no-pie` 自己实现 syscall，且不能用整数除法
   （无硬件 idiv，会拉进 libgcc）。详见 [`docs/boot-log-stage8.md`](docs/boot-log-stage8.md)。
6. **UART 接收判据（六轮迭代定案）**：`0x04` 是**收发共用的数据寄存器**，外部数据到达也写进这个单元。
   最关键的结论是 **`0x04` 清不掉**：`writel(0)` 被硬件当无效写忽略，读回仍是上一个字节，
   于是"读到就回显"会自激，实测刷出 160+ 个 `'0'` 把真实输入全淹掉。
   唯一可靠判据是**值是否变化**：记住上一次的字节（`zx_seen`），只有读到的值与之不同才认作新字符；
   再叠加 60ms 门限，抑制抢 autoboot 的空格与 XMODEM 控制字节被连续快读。
   `0x14` 恒为 `0x90`，`0x100` 位是 **TX 忙**标志，不是 RX 就绪 —— 早期靠 200ms 定时器扫寄存器
   观察到的 `0x90↔0x190` 跳变，其实是监控自己打印造成的假象。
   六轮否证与最终方案见 [`docs/boot-log-stage9.md`](docs/boot-log-stage9.md)。

启动日志原文见 [`docs/boot-log.md`](docs/boot-log.md)、[`docs/boot-log-stage8.md`](docs/boot-log-stage8.md)、
[`docs/boot-log-stage9.md`](docs/boot-log-stage9.md)。

---

## 工作状态

| 项目 | 状态 |
|---|---|
| U-Boot 命令行 | ✅ |
| DTB dump / 反编译 | ✅ 见 `dts/`（1539 行） |
| mainline 内核启动 + earlycon | ✅ |
| `debug_ll` 虚拟地址修复 | ✅ 已验证，物理 `0x94404004` / 虚拟 `0xf5109004` |
| 内核定时器（`arm_global_timer` 无 clk 回退） | ✅ 500MHz，`sched_clock` 2ns |
| 时钟 provider（gate/LSP/osc/PLL） | ✅ 已板验，见 `kernel/clk-zx.c` |
| 时钟 fixed-factor / mux / divider | 🧪 离线编译干净，待板验 |
| GPIO / pinctrl / reset | ❌ 待开发 |
| 用户态 `/init`（PID 1） | ✅ 3KB freestanding，无 libc / 无 NEON |
| 串口发送 | ✅ 写 `0x94404004`，字符间 ≈120µs 忙等 |
| 串口接收（键盘输入） | ✅ 值变化判据 + 60ms 门限，`help` / `info` 实测可用 |
| 完整 tty 控制台（pl011 适配） | ❌ 已证否 —— PrimeCell ID 读 0，布局非标，只能自建驱动 |
| initramfs | ✅ 内嵌，`CONFIG_INITRAMFS_SOURCE` |
| rootfs | ❌ 未定（全内存 / NAND 原厂 squashfs / 自建） |
| SPI NAND 驱动（`zxic,zx-denali-nand`） | ❌ 无 mainline 驱动 |
| 以太网 / 交换芯片（`zte,zx27912x-*`） | ❌ 私有 IP，零文档 |
| PON MAC / 光模块 | ❌ 最难，不保证成功 |
| 写入 NAND + 回滚方案 | ❌ 目前全程只在 RAM 里跑，未写过 flash |

---

## 快速复现

需要：USB-TTL（CP210x/CH340 均可）、Linux 主机、ARM 交叉工具链。

```bash
# 1. 串口上传工具
python tools/uart_tool.py -p COM3 --catch 900 --jobfile job.json

# 2. 打包 legacy uImage（bootm 需要，U-Boot 无 bootz / go）
python tools/mk_uimg.py zImage uimage.bin 0x46ff0040

# 3. kernel 侧改动见 kernel/ 目录，配置片段见 kernel/config/fragment.config
```

U-Boot 侧命令顺序（详见 `docs/uboot-notes.md`）：

```
setenv bootargs earlycon=zxic,0x94404004 ignore_loglevel
loadx 0x46ff0000          # XMODEM-1K 上传
cp.b 0x5f72a540 0x47500000 0x799d   # DTB 复制到独立地址
md.l 0x47500000 1         # 应打印 edfe0dd0
bootm 0x46ff0000 - 0x47500000
```

---

## 参与

如果你手上有 ZX279127S / ZX279128R / ZX279128S 的设备（创维、中兴、D-Link 的若干型号都用这代芯片），
最有价值的贡献是：

- **不同批次的完整 DTS dump**（`fdtcontroladdr` + `md.b` 拉回来即可，方法见 docs）
- **`/proc/iomem`、`lsmod`、原厂内核版本号**
- 任何私有 IP 的寄存器手册或厂商 SDK 片段

这些能直接补齐 NAND / 以太网驱动缺的信息。

## License

- `kernel/` 下的内核代码与补丁：**GPL-2.0**
- `tools/` 下脚本：**MIT**
- `docs/`、`dts/`：**CC-BY-4.0**

内核部分来自 Linux v6.6，遵循其原始许可证。
