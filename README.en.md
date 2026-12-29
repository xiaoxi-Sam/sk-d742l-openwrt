# SK-D742L / ZXIC ZX279127S — mainline Linux bring-up

Running **mainline Linux 6.6** on a stock ISP GPON ONT (Skyworth **SK-D742L**, SoC
**ZTE/ZTE Microelectronics ZX279127S**), documented step by step.

This is **not** a finished firmware image. It is a reproducible bring-up log: the
toolchain, the reverse-engineered register facts, and the dead ends, so the next
person with this chip does not have to start from "why is my UART silent".

> **Status:** mainline 6.6 boots, reaches userspace, runs a 3 KB freestanding
> PID 1 shell, and the UART console is **bidirectional and usable** — keystrokes
> reach the shell, `help` / `info` / `ticks` all return clean output with no stray
> characters. The RX decision rule is "the value in `0x04` changed", plus a 60 ms
> guard against buffered leftovers.
> **Not working yet:** SPI NAND, Ethernet/switch, PON MAC. Those are private IP
> with no mainline driver and no public documentation.

---

## Why this repository exists

OpenWrt's position on the ZX279128R/S family (Cortex-A9) is *"SoC isn't supported"*
(see [thread 1](https://forum.openwrt.org/t/support-for-zx279128s/196946),
[thread 2](https://forum.openwrt.org/t/why-do-affordable-wi-fi-6-routers-like-the-zte-zxhn-e1600-and-h3601-not-support-openwrt/195814/3)).

A very common confusion worth clearing up: **ZX279133** (dual-core Cortex-A53, used
in Skyworth SK-D840N, ZTE F7005MV3, etc.) *does* get OpenWrt ports within days —
because **the vendor firmware on that generation is itself OpenWrt-based**. Those
ports just tweak the boot arguments and swap the rootfs.

The Cortex-A9 generation (**ZX279127S / ZX279128R / ZX279128S**) is a completely
different story. Vendor firmware is a proprietary VxWorks-ish stack, there is no
OpenWrt lineage to lean on, and no BSP kernel source is published. So a BSP has to
be built from mainline from scratch. That is what this repo records.

If you found this page because you have a ZX279127S/ZX279128 device bricked or
half-working — the findings below are the part you actually need.

---

## Hardware

| Item | Value |
|---|---|
| Model | Skyworth SK-D742L |
| Firmware | V2.0.0 |
| SoC | ZXIC ZX279127S, ARMv7 **Cortex-A9 single core**, 1 GHz (CPUID `414fc091`) |
| RAM | 512 MB DDR3 @ physical `0x40000000` |
| Flash | 256 MB SPI NAND, GigaDevice/ESMT, ID `c8 92 c8`, block 128 KB / page 2048 / OOB 64 |
| UART | 115200 8N1, base `0x94404000`, **all registers shifted +4 bytes** |
| U-Boot | `2021.01`, `bootdelay` raised to 5, **no `bootz`, no `go`, no `md5sum`** |
| Management | device `192.168.1.1`, PC set to `192.168.1.200/24` |

### UART wiring

Three wires, crossed, **do not connect VCC**:

```
USB-TTL TX  ->  board RX
USB-TTL RX  ->  board TX
GND         ->  GND
```

### SPI NAND partition layout

| Partition | Offset | Size |
|---|---|---|
| boot | `0x0000000` | `0x200000` |
| kernel0 | `0x0200000` | `0x2000000` |
| kernel1 | `0x02200000` | `0x2000000` |
| others | `0x04200000` | `0x600000` |
| parameter | `0x04800000` | `0x400000` |
| usercfg | `0x04C00000` | `0x800000` |
| middleware | `0x05400000` | `0x400000` |
| wlan | `0x05800000` | — |
| phoneapp0/1 | `0x05C00000` / `0x05E00000` | — |
| osgi0 | `0x06000000` | `0x1E00000` |
| osgi1 | `0x07E00000` | `0x1E00000` |
| plugin_data | `0x09C00000` | `0x6000000` |
| awifi | `0x0FC00000` | — |

There is **no spare kernel2** partition, so the usual ZX279133 trick of staging an
initramfs there is not available.

**Nothing in this repo has ever been written to flash.** Everything runs from RAM
via `bootm`. The original firmware is intact.

---

## Reverse-engineering findings

These took the longest and are the most reusable part of the project.

### 1. UART registers are shifted by +4

The PL011-compatible block does **not** sit at standard offsets. Everything is
displaced by one 32-bit word:

```
standard PL011        this SoC
UARTDR  +0x00   ->    +0x04     data register (see below)
UARTCR  +0x30   ->    +0x34     reads 0x00000301 = UARTEN|TXE|RXE
```

Reproduce under U-Boot with `mw.l`:

```
=> mw.l 0x94404000 0x41     <- nothing on the wire
=> mw.l 0x94404004 0x45     <- prints "E"     OK
=> md.l 0x94404034 1
94404034: 00000301          <- that is UARTCR
```

Characters need roughly 120 µs of busy-wait between them, otherwise adjacent
bytes overwrite each other (observed as dropped characters, e.g. `Z292-EL-K`).

### 2. The data register is shared between TX and RX — and `FR` lies

This is the finding that cost the most time, and the one most likely to trip up
anyone else.

`0x04` is a **single cell used for both directions**: writing transmits, and an
incoming byte from the line also lands in the same cell. Reading it returns the
last value written — including your own output.

Consequence: naively polling `0x04` for "non-zero means received" creates a
self-sustaining echo loop. The shell echoes a character, the echo stays in the
register, the next poll reads it back as "input", echoes again.

The status register `0x14` looks like the obvious fix, and it is a trap. On this
SoC it stays at `0x90` **permanently**; during an injection test where `a b c d CR`
provably arrived in `0x04`, bit `0x100` never asserted even once. Bit `0x100` is a
**TX-busy** flag, not RX-ready. An earlier diagnostic observed `0x90 <-> 0x190`
transitions that lined up suspiciously well with keystrokes — that correlation was
an artifact of the register-monitor itself printing through the same UART.

**And here is the second trap: `0x04` cannot be cleared.** `writel(0, 0x04)` is
silently ignored by the hardware — the cell still reads back the previous byte.
So "read it, then write 0 to consume it" does **not** work. On real hardware that
approach produced a runaway loop printing 160+ `'0'` characters (the U-Boot
leftover `0x30`), drowning out every real keystroke.

The only reliable decision rule is **edge detection on the value**:

```c
static u32 zx_seen = 0xFFFFFFFF;   /* last value observed in 0x04 */
static unsigned long zx_last_j;    /* time of last accepted byte */

static int zx_getc(void)
{
        u32 v = readl(base + 0x04);

        if (!(v & 0xff))
                return -1;
        if (v == zx_seen)
                return -1;              /* unchanged = old leftover */

        zx_seen = v;

        /* leftovers pop out back-to-back; real input is >60 ms apart */
        if (time_before(jiffies, zx_last_j + msecs_to_jiffies(60)))
                return -1;
        zx_last_j = jiffies;

        return v & 0xff;
}
```

Three more details that matter:

- **Do not touch `zx_seen` on the write path.** Writing does not change what
  `0x04` reads back, so syncing `zx_seen` during TX desynchronises it from the
  real RX value and injects one stray character after every keystroke.
- **Do not echo characters one by one.** The echo writes `0x04`, which fights the
  RX value-change detection. Echo the whole line on Enter instead
  (`  > help`), which keeps the console readable without disturbing RX.
- **Flush leftovers at init**: read `0x04` until two consecutive reads agree, and
  use that as the baseline. Autoboot-race spaces and XMODEM control bytes
  otherwise linger in the receive side.

The full six-round investigation (five ruled-out approaches, with logs) is in
[`docs/boot-log-stage9.md`](docs/boot-log-stage9.md).

Also worth knowing: the PrimeCell ID registers at `0xFE0` read **all zero**, so
`amba-pl011` will never bind no matter what you put in the device tree. A small
polling driver is the only route.

Register reference:

| Offset | Meaning | Value observed |
|---|---|---|
| `0x00` | status / unknown | `0x01060000` constant |
| `0x04` | **data, TX and RX shared** — write transmits, reads back last RX byte; **cannot be cleared with `writel(0)`** | last byte received |
| `0x14` | `FR` — TX busy, *not* RX | `0x90` idle, `0x190` TX busy |
| `0x24` | `IBRD` | 13 |
| `0x28` | `FBRD` | 36 → `uartclk = 115200*16*(13+36/64) = 24,998,400` (25 MHz) |
| `0x30` | `LCR_H` | `0x70` (8N1 + FIFO) |
| `0x34` | `CR` | `0x301` (UARTEN\|TXE\|RXE) |
| `0x38` | `IFLS` | `0x12` |
| `0xFE0` | PrimeCell ID | **all zero** |

### 3. `bootm` does not hand the DTB to the kernel

U-Boot's legacy `bootm` path does not populate `r2`, so the DTB must be passed
explicitly. Passing `fdtcontroladdr` directly triggers a data abort inside
U-Boot's own fixup stage (`ft_board_setup`), which resets the board. The workaround
is to copy the blob somewhere else first:

```
setenv bootargs earlycon=zxic,0x94404004 ignore_loglevel keep_bootcon
loadx 0x46ff0000                    # XMODEM-1K, ~7 KB/s
cp.b 0x5f72a540 0x47500000 0x799d   # copy U-Boot's own DTB
md.l 0x47500000 1                   # must print edfe0dd0
bootm 0x46ff0000 - 0x47500000
```

**Do not boot with a rebuilt DTB.** The vendor DTB passes through
`ft_board_setup` and grows from 31,209 to 43,496 bytes; the kernel then loses the
`/memory` node entirely (no `Zone ranges`, no `Memory:`, cma reports `limit 0x0`).
Build a kernel only, and always boot it with the vendor's DTB.

### 4. Static glibc dies with SIGILL

A `-static` glibc program (332,876 bytes) is killed immediately:

```
Kernel panic - not syncing: Attempted to kill init! exitcode=0x00000004
```

`0x04` is `SIGILL`, not a return code:

```
$ arm-none-linux-gnueabihf-readelf -A init
  Tag_FP_arch: VFPv3
  Tag_Advanced_SIMD_arch: NEONv1      <-- glibc's SIMD memcpy/strlen
```

On this A9 configuration the NEON path is not usable, and the first SIMD
instruction in `memcpy` is rejected by the CPU. The init must be freestanding:

```
arm-none-linux-gnueabihf-gcc -nostdlib -ffreestanding -fno-stack-protector -fno-builtin -no-pie -fno-pie -Os -march=armv7-a -mfloat-abi=soft -mgeneral-regs-only -Wl,-e,_start -o init zxsh.c
```

Result: ~3 KB, `EXEC` (not PIE), zero VFP/SIMD attributes. Two traps:

- `-no-pie -fno-pie` is mandatory — a static PIE needs libc-style
  self-relocation, which nothing performs here.
- **No integer division.** Cortex-A9 has no hardware divide, so `v / 10` pulls in
  `__aeabi_idivmod` from libgcc. `putnum()` walks a table of powers of ten instead.

### 5. `arm_global_timer` has no clock provider

The DT node `timer@00800200` points its `clocks` at `zxic,zx-fixed-factor`, which
has no mainline driver. `of_clk_get()` fails, the driver bails with `-EINVAL`, and
the kernel dies inside `calibrate_delay()`. The fix is a fallback in
`drivers/clocksource/arm_global_timer.c`: use `clock-frequency` when no clock is
available, and a sane default if that is missing too. Running at 500 MHz gives
`BogoMIPS` 1000 and a 2 ns `sched_clock`.

An earlier `debug_ll` bug is also worth mentioning: `addruart` returned a physical
address where a virtual one was expected, producing `out of vmalloc space`. The
correct pair here is physical `0x94404004` / virtual `0xf5109004`.

---

## Current status

| Item | Status |
|---|---|
| U-Boot command line | ✅ works (`bootcmd=zxboot`, `bootdelay` raised to 5) |
| DTB dump / decompile | ✅ `dts/` (1,539 lines) |
| mainline kernel boot + earlycon | ✅ |
| `debug_ll` address fix | ✅ validated |
| timer (`arm_global_timer` fallback) | ✅ 500 MHz, 2 ns `sched_clock` |
| clock provider (gate/LSP/osc/PLL) | ✅ validated on hardware, see `kernel/clk-zx.c` |
| clock fixed-factor / mux / divider | 🧪 compiles clean, pending board validation |
| GPIO / pinctrl / reset | ❌ not started |
| userspace `/init` as PID 1 | ✅ 3 KB freestanding, no libc, no NEON |
| UART transmit | ✅ write `0x04`, ~120 µs gap |
| UART receive | ✅ value-change rule + 60 ms guard; `help` / `info` verified on hardware |
| full tty console (`pl011`) | ❌ ruled out — PrimeCell ID reads zero, non-standard layout |
| initramfs | ✅ built in via `CONFIG_INITRAMFS_SOURCE` |
| rootfs | ❌ undecided (RAM-only / vendor squashfs / own OpenWrt rootfs) |
| SPI NAND driver | ❌ no mainline driver |
| Ethernet / switch | ❌ private IP, zero documentation |
| PON MAC / optical | ❌ hardest part, success not guaranteed |
| writing to NAND / rollback plan | ❌ **nothing has been written to flash yet** |

Boot log excerpts live in [`docs/boot-log.md`](docs/boot-log.md),
[`docs/boot-log-stage8.md`](docs/boot-log-stage8.md) and
[`docs/boot-log-stage9.md`](docs/boot-log-stage9.md).

---

## Reproducing

Requirements: a USB-TTL adapter (CP210x/CH340 both fine), a Linux build host, and
an ARM cross toolchain.

```bash
python tools/uart_tool.py -p COM3 --catch 900 --jobfile job.json
python tools/mk_uimg.py zImage uimage.bin 0x46ff0040
```

Kernel-side changes are in `kernel/`, config fragment in
`kernel/config/fragment.config`. U-Boot notes in `docs/uboot-notes.md`.

The upload path is XMODEM-1K at roughly 7 KB/s, so a 4.5 MB image takes about
11 minutes. Cold boot clears DRAM every time, so the image must be re-uploaded on
each power cycle.

---

## Call for help

The most valuable contributions right now, in order:

1. **A complete DTS dump from a different batch or a different model** using this
   SoC family. It is a one-liner under U-Boot — `md.b` from `fdtcontroladdr` — and
   the method is in `docs/`. Different board revisions carry different
   `outerphy_desc` / `vid_list` tables, which is exactly the data needed for
   Ethernet and PON.
2. **`/proc/iomem`, `lsmod`, and the vendor kernel version string** from a running
   stock unit. That maps which drivers own which address ranges.
3. **Any register manual, SDK fragment, or GPL source drop** covering the Denali
   NAND controller (`zxic,zx-denali-nand`) or the PON MAC.

Devices believed to use this generation and therefore useful: Skyworth SK-D742L /
SK-D742N, ZTE F6xx series (A9 models), D-Link and Tenda ONTs from the same era.
If you are unsure whether your unit qualifies, dump the DTS and compare `compatible`
against `zte,zx279127s`.

中文说明见 [README.md](README.md)。

---

## License

- `kernel/` — GPL-2.0
- `tools/` — MIT
- `docs/`, `dts/` — CC-BY-4.0

Kernel code derives from Linux v6.6 and follows its original license.
