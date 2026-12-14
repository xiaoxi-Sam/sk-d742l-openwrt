# 阶段 6：mainline 6.6 完整启动（2026-12-14 10:16，里程碑）

第一次把自编内核从 `Starting kernel` 一路跑到 `kernel_init`。前面所有卡点（MMU、L2、定时器）都已清除。

引导方式：原厂 DTB（`cp.b 0x5f72a540 0x47500000 0x799d`）+ 自编 uImage，
`bootargs = earlycon=zxic,0x94404004 ignore_loglevel keep_bootcon`。

## 关键片段

```
Memory policy: Data cache writeback
OF: reserved mem: 0x5e78e000..0x5fffffff (25032 KiB) map non-reusable pon_rsvmem
cma: Reserved 16 MiB at 0x5d400000 on node -1
Zone ranges:
  Normal   [mem 0x0000000040000000-0x000000005fffffff]
Memory: 467132K/524288K available (7168K kernel code, 636K rwdata, ...)
L2C-310: CACHE_ID 0x410000c9, AUX_CTRL 0x46020001
global-timer: no clk, assume 250000000 Hz
GIC: PPI11 is secure or misconfigured
sched_clock: 64 bits at 250MHz, resolution 4ns
clocksource: arm_global_timer: mask: 0xffffffffffffffff
Switching to timer-based delay loop, resolution 4ns
Calibrating delay loop (skipped), value calculated using timer frequency.. 500.00 BogoMIPS (lpj=2500000)
CPU0: Spectre v2: using BPIALL workaround
devtmpfs: initialized
clocksource: Switched to clocksource arm_global_timer
...
clk: Disabling unused clocks
/dev/root: Can't open blockdev
VFS: Cannot open root device "" or unknown-block(0,0): error -6
Kernel panic - not syncing: VFS: Unable to mount root fs on unknown-block(0,0)
```

## 两个必须记住的坑

1. **全局定时器必须有 clk，否则内核静默挂死**
   原厂 DTS 里 `timer@00800200` 的 `clocks = <a9_periphclk>` 指向 `zxic,zx-fixed-factor`，
   mainline 没有这个时钟驱动，`of_clk_get()` 失败后驱动直接 `-EINVAL` 退出，
   `timer_probe: no matching timers found`，内核永久停在 `calibrate_delay`。
   解法见 `kernel/patches/0001-arm-global-timer-fallback-rate.patch`：读不到 clk 时回退
   `clock-frequency` 属性、再不行用 250 MHz。实测 250 MHz 能跑完全程，
   但 `500.00 BogoMIPS` 说明真实频率应为 **500 MHz**（当前时间走慢一半）。

2. **不要用重编的 DTB 直接引导**
   改时钟/串口后重编的 DTB（31,209 B）经 U-Boot `ft_board_setup` 后被撑到 43,496 B，
   内核拿到的 fdt 里 `/memory` 没了：`Zone ranges` / `Memory:` / `OF: reserved mem` 三行全部消失，
   cma 报 `limit (0x00000000)`。现阶段最稳的做法是**只编内核、用原厂 DTB**，
   靠驱动侧回退解决时钟问题。

## 当前缺口（按优先级）

- `GIC: PPI11 is secure or misconfigured` —— 定时器中断被当成 secure 组，tick 不可靠
- 无 rootfs：`root=` 为空，且没有 NAND/MMC 驱动，`/dev/root` 打不开
- 控制台仍是 earlycon（`keep_bootcon` 保住的），`ttyAMA0` 未注册成功
