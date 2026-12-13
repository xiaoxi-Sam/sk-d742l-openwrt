# 串口实测日志（原文）

以下均为 TTL 串口 115200 8N1 抓取，未做删改（仅去除控制字符）。

## 1. 冷启动 → U-Boot

```
Boot SPI NAND
start read bootheader
start read secondboot
non secure boot
Jump
DDR4 8 rate 0x0000042A bit size 0x20000000

U-Boot 2021.01-svn308776 (Mar 19 2025 - 09:19:18 +0800)

Model: ZTE ZX279127S
DRAM:  512 MiB
Relocation Offset is: 19072000, fdt_blob: 0x5f72a540
set baud 115200,uart 94404000
...
Hit any key to stop autoboot: 1  0
=>
```

关键点：

- `non secure boot` —— **没有开安全启动**（另外两条佐证：kernel 分区头 `u32[0x10]==0` 无签名块、启动日志无 `RSA Verify OK`）
- `fdt_blob: 0x5f72a540` —— 设备树在这里，`totalsize = 0x799d`(31133)
- 从 `bx 0` 复位到重新出 `=>` 只需 **2 秒**；冷启动约 40 秒
- 若停在 `Jump` 说明 DDR 初始化失败（掉电不彻底），需断电 20 秒以上

## 2. legacy uImage 引导（无 DTB）

```
## Booting kernel from Legacy Image at 46ff0000 ...
   Image Name:   ZX279127S zImage uart4
   Image Type:   ARM Linux Kernel Image (uncompressed)
   Data Size:    4508952 Bytes = 4.3 MiB
   Load Address: 46ff0040
   Entry Point:  46ff0040
   Verifying Checksum ... OK
   XIP Kernel Image

Starting kernel ...
```

## 3. 把 U-Boot 自己的 fdt 直接传给 bootm —— U-Boot 崩了

```
## Flattened Device Tree blob at 5f72a540
   Booting using the fdt blob at 0x5f72a540
   XIP Kernel Image
   Using Device Tree in place at 5f72a540, end 5f734edc
data abort
pc : [<5ff72c6c>].   lr : [<5ff80bd8>]
sp : 5f729e88  ip : 00000004. fp : 5ff72f94
r4 : 5f72a540
Resetting CPU ...
```

崩在 U-Boot 的 fixup 阶段，不是内核的问题。修法：`cp.b` 复制一份到独立地址再传。

## 4. 用独立 DTB 副本引导 —— 内核真正跑起来了

```
## Booting kernel from Legacy Image at 46ff0000 ...
   Verifying Checksum ... OK
## Flattened Device Tree blob at 47500000
   Booting using the fdt blob at 0x47500000
   XIP Kernel Image
   Using Device Tree in place at 47500000, end 4750a99c
ft_board_setup
ft_fixup_flash spi-nand0
ft_fixup_flash-spinand

Starting kernel ...

Booting Linux on physical CPU 0x0
Linux version 6.6.0-dirty (user@...) (arm-none-linux-gnueabihf-gcc 13.2.1) #3 Sun Dec 13 21:37:09 CST 2026
CPU: ARMv7 Processor [414fc091] revision 1 (ARMv7), cr=18c5387d
CPU: PIPT / VIPT nonaliasing data cache, VIPT aliasing instruction cache
OF: fdt: Machine model: ZTE ZX279127S
earlycon: zxic0 at MMIO 0x94404004 (options '')
printk: bootconsole [zxic0] enabled
printk: debug: ignoring loglevel setting.
Memory policy: Data cache writeback
OF: reserved mem: 0x5e78e000..0x5fffffff (25032 KiB) map non-reusable pon_rsvmem
cma: Reserved 16 MiB at 0x5d400000 on node -1
BUG: mapping for 0x94404000 at 0x94404000 out of vmalloc space
------------[ cut here ]------------
kernel BUG at arch/arm/mm/mmu.c:756!
PC is at arm_pte_alloc+0x54/0x70
LR is at __create_mapping+0x280/0x2ec
fp : 94404000
```

**这一段就是里程碑**：内核识别了 CPU、解析了 DTB、匹配了 machine、
初始化了 earlycon 并开始打日志——只差 `debug_ll_io_init()` 那处映射地址没修。

## 5. 原厂系统启动（对照）

原厂固件本身是 Linux，串口能看完整启动过程：

```
region code:310
region name:Guangdong
sky: found config xml [/etc/gponcfg/db_default_Guangdong_cfg.xml]
model: SK-D742L
softversion: V2.0.0
...
.close uart!
```

注意最后一行 `.close uart!` —— **原厂系统启动完就关闭串口控制台**，
所以原厂系统下串口敲命令没有回显，这是正常现象，不是线的问题。