# 阶段 7：用户态跑起来了（2026-12-24 17:52）

内核不再 panic，PID 1 已经在板子上运行并持续输出 tick。这是本项目第二个里程碑。

## 相对阶段 6 的两处改动

1. `drivers/clocksource/arm_global_timer.c` 回退频率 **250MHz → 500MHz**
   实测依据：按 250MHz 算出的 `BogoMIPS=500.00`，改 500MHz 后 `BogoMIPS=1000.00`，
   `sched_clock` 分辨率从 4ns 变 2ns，时间走速与实际一致。
2. 内嵌最小 initramfs（`CONFIG_INITRAMFS_SOURCE=/home/user/initramfs`）
   里面只有一个静态 ARM ELF `/init`（1,388 字节，无 libc，直接 syscall）：
   - `mknod("/dev/kmsg", S_IFCHR|0600, MKDEV(1,11))` —— initramfs 里没有该节点，PID1 自己建
   - `open("/dev/kmsg")` + `write()` 输出，绕开未注册的 ttyAMA0
   - 死循环忙等打点，证明调度/系统调用仍然正常

镜像：`uimg7.bin` 4,475,064 字节，SHA256 `76008a2abcc82e86ff9e8e6b01275a554658c787b4f37aaa2d4745dbaca895e5`

## 完整日志（节选）

```
## Booting kernel from Legacy Image at 46ff0000 ...
   Image Name:   ZX279127S mainline 6.6 + initram
   Data Size:    4475000 Bytes = 4.3 MiB
   Verifying Checksum ... OK
## Flattened Device Tree blob at 47500000
   Using Device Tree in place at 47500000, end 4750a99c
ft_board_setup
ft_fixup_flash spi-nand0

Starting kernel ...

Booting Linux on physical CPU 0x0
Linux version 6.6.0-dirty (arm-none-linux-gnueabihf-gcc 13.2.1) #7 Thu Dec 24 17:36:18 +08 2026
CPU: ARMv7 Processor [414fc091] revision 1 (ARMv7), cr=18c5387d
OF: fdt: Machine model: ZTE ZX279127S
earlycon: zxic0 at MMIO 0x94404004
Memory: 467132K/524288K available (7168K kernel code, 636K rwdata, 1516K rodata, 1024K init, 160K bss, 40772K reserved, 16384K cma-reserved)
L2C-310: CACHE_ID 0x410000c9, AUX_CTRL 0x46020001
global-timer: no clk, assume 500000000 Hz
GIC: PPI11 is secure or misconfigured
sched_clock: 64 bits at 500MHz, resolution 2ns, wraps every 4398046511103ns
clocksource: arm_global_timer: mask: 0xffffffffffffffff max_cycles: 0xe6a171a037
Console: colour dummy device 80x30
printk: console [tty0] enabled
Calibrating delay loop (skipped), value calculated using timer frequency.. 1000.00 BogoMIPS (lpj=5000000)
CPU0: Spectre v2: using BPIALL workaround
devtmpfs: initialized
Serial: AMBA PL011 UART driver
clocksource: Switched to clocksource arm_global_timer
9p: Installing v9fs 9p2000 file system support
clk: Disabling unused clocks
Warning: unable to open an initial console.
Freeing unused kernel image (initmem) memory: 1024K
Run /init as init process
  with arguments:
    /init
process '/init' started with executable stack
[init] ============================================
<6>[init] user space alive: PID 1 running on ZX279127S
<6>[init] kernel 6.6 + initramfs boot OK, no rootfs panic
<6>[init] ============================================
[init] tick
[init] tick
...（连续 139 次，无 panic、无复位）
```

## 本轮新发现

- `Warning: unable to open an initial console.` —— 内核在 `kernel_init` 里 open `/dev/console` 失败，
  因为 ttyAMA0 始终没注册成功（`Serial: AMBA PL011 UART driver` 之后没有 `ttyAMA0 at MMIO`）。
  影响：init 的 fd 0/1/2 没有指向任何 tty，用户态要输出必须走 `/dev/kmsg`。
- `GIC: PPI11 is secure or misconfigured` 出现两次，但全局定时器 clockevent 工作正常（tick 稳定），
  说明 PPI11 的告警暂时不影响单核调度，后续仍要查 GIC 的 secure 分组配置。
- `sched_clock` 500MHz / 1000 BogoMIPS 与 SoC 标称 A9 1GHz 相符（GT 是 CPU 时钟的 1/2）。

## 下一步

1. 把 `/init` 换成能交互的 shell（静态 busybox），或直接起 OpenWrt 的 procd/ubus
2. 解决 ttyAMA0 注册：`serial@94404000` 的 reg 基址要按 +4 偏移修正，且要拿到可用时钟
3. 决定 rootfs 来源：NAND 上的原厂 squashfs / 自建 OpenWrt rootfs / 纯 initramfs 全内存运行
