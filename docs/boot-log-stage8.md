# 阶段 8：用户态 shell 与 UART 接收寄存器定位

日期：2026-12-24
内核：mainline v6.6.0-dirty
设备：创维 SK-D742L / ZXIC ZX279127S

本阶段结论分三块：**内核首次跑起用户态**、**glibc 静态程序为什么被 SIGILL 杀掉**、**UART 接收寄存器的实测定位**。

---

## 1. 用户态跑通（PID 1）

`CONFIG_INITRAMFS_SOURCE=/home/user/initramfs` 内嵌 3,076 字节的 freestanding `/init`，启动日志：

```
devtmpfs: initialized
[zxuart] polled uart registered as /dev/zxuart (10:200)
Freeing unused kernel image (initmem) memory: 1024K
Run /init as init process
[init] ===================================
[init] ZX279127S user space alive, PID 1
[init] freestanding shell, no libc, no NEON
[init] type 'help' for commands
[init] ===================================
zx279127s # 
```

无 panic，`/dev/zxuart` 由 `mount devtmpfs /dev` 自动生成节点（`mknod` 作为 fallback）。

---

## 2. 为什么 glibc 静态程序会被 SIGILL

第一版 `/init` 用 `-static` 链接 glibc，大小 332,876 字节。启动后立刻：

```
Kernel panic - not syncing: Attempted to kill init! exitcode=0x00000004
CPU: 0 PID: 1 Comm: init Not tainted 6.6.0-dirty #9
```

`exitcode=0x04` 是 **SIGILL**，不是返回码。原因用 readelf 一查就明白：

```
$ arm-none-linux-gnueabihf-readelf -A init
  Tag_FP_arch: VFPv3
  Tag_Advanced_SIMD_arch: NEONv1      <-- glibc 静态库带 NEON 指令
```

ZTE 这颗 A9 在实际配置下没有可用的 NEON 通道，glibc 里 memcpy/strlen 的 SIMD 变体第一条指令就被 CPU 判非法。

**结论：这颗 SoC 上不能直接链 glibc。** 换成 `-nostdlib -ffreestanding -mfloat-abi=soft -mgeneral-regs-only`，
自己用 `svc #0` 实现 `write/read/open/dup2/mount/mknod/reboot`：

| | 旧版 | 新版 |
|---|---|---|
| 大小 | 332,876 B | **3,076 B** |
| 依赖 | 静态 glibc | 无 |
| FP/SIMD 属性 | VFPv3 + NEONv1 | **无** |
| ELF 类型 | 静态 PIE（需自重定位） | **EXEC 非 PIE** |

两个容易踩的点：

- 必须 `-no-pie -fno-pie`。静态 PIE 需要 libc 自己做 self-relocation，内核不代劳。
- **不要用整数除法**。Cortex-A9 无硬件 idiv，`v / 10` 会拉进 `__aeabi_idivmod`（libgcc），
  所以 `putnum()` 改成查 10 的幂表做减法。

---

## 3. UART 接收寄存器定位（关键）

### 3.1 先确认"发送"没问题

写 `0x94404004` 即发送，每字符后需 ≈120µs 忙等，内核日志能稳定输出。这一侧早期就通了。

### 3.2 接收读到的是自己写进去的东西

第一版轮询"读 `0x04`，非 0 即字符"，结果开机后屏幕刷出一串 `0000...`，再发命令又刷 `xxxx...`：

```
[init] 收到并执行了命令 → unknown: 000000...
[init] 重新 prompt → zx279127s #
```

这些 `'0'`/`'x'` 全是 shell 自己回显时写进 `0x04` 的值，被下一次读回，形成**自激循环**。
说明 `0x04` 是"写入即发送、读回自己"的回环寄存器，真实 RX 不在这个偏移，或者必须先看状态。

### 3.3 用寄存器变化监控定位

在驱动里加 `timer`，每 200ms 扫一遍 `0x94404000 ~ 0x9440404C`，任何偏移变化就 `printk`：

```c
for (i = 0; i < 20; i++) {
    v = readl(base + i * 4);
    if (v != snap[i]) {
        pr_info("[zxmon] +%02x: %08x -> %08x\n", i * 4, snap[i], v);
        snap[i] = v;
    }
}
```

上板后由 PC 侧每 1.5 秒注入一个 `a..z` 字符，抓到的日志：

```
[zxmon] +14: 00000190 -> 00000090
[zxmon] +14: 00000090 -> 00000190
[zxmon] +14: 00000190 -> 00000090
[zxmon] +04: 0000000d -> 00000039
[zxmon] +04: 00000039 -> 00000030
[zxmon] +04: 00000030 -> 00000031
```

### 3.4 结论

| 偏移 | 作用 | 判据 |
|---|---|---|
| `0x04` | 数据寄存器（写发送） | 读会回读自己刚写的值，**不能无脑读** |
| `0x14` | **状态寄存器 FR** | 只在 `0x90` / `0x190` 之间跳，差值 `0x100`，与"收到字符"时刻严格对齐 |
| `0x24` | IBRD = 13 | |
| `0x28` | FBRD = 36 | `uartclk = 115200×16×(13+36/64) = 24,998,400` = 25MHz |
| `0x30` | LCR_H = 0x70 | 8N1 + FIFO |
| `0x34` | CR = 0x301 | UARTEN / TXE / RXE |
| `0x38` | IFLS = 0x12 | |
| `0xFE0` | PrimeCell ID | **全 0** → amba-pl011 永远 probe 不上 |

因此正确的接收姿势是：

```c
u32 fr = readl(base + 0x14);
if (!(fr & 0x100))     /* 无数据 */
    return -1;
return readl(base + 0x04) & 0xff;
```

`0x100` 位的语义在标准 PL011 里对应 RI，但在本 SoC 上实测与数据到达同步，
按"数据就绪"使用。下一版内核按此实现，并在命中时把 `r00`/`r04` 原值一并 `printk` 做最终确认。

---

## 4. 镜像

| 文件 | 大小 | SHA256 | 说明 |
|---|---|---|---|
| uimg9.bin | 4,671,568 | `42772faf…` | `/dev/zxuart` + glibc shell，init 被 SIGILL 杀 |
| uimg10.bin | 4,480,368 | `cfa94c8e…` | 换 freestanding shell，**banner 正常** |
| uimg11.bin | 4,479,992 | `d0c61bb2…` | 加 200ms 寄存器监控，**定位到 FR=0x14** |
| uimg12.bin | 4,479,736 | `838869ad…` | 按 `FR & 0x100` 判据接收 + `[zxrx]` 探针，**待上板验证** |

---

## 5. 下一步

1. 按 `FR & 0x100` 判据实现接收，上板验证能否收到键入字符
2. 收到之后，把 `tty` 层挂起来（或保持 misc + 自建 shell，先能用）
3. 再谈 rootfs：initramfs 全内存 / NAND 原厂 squashfs / 自建 OpenWrt rootfs
4. NAND 驱动是写 flash 的前提，目前**全程只在 RAM 跑，未写过任何 flash**
