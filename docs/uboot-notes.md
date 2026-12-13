# U-Boot 使用笔记

版本：`U-Boot 2021.01-svn308776 (Mar 19 2025)`，`Model: ZTE ZX279127S`。

## 命令集（实测可用）

```
zxboot              启动原厂系统（读 NAND 内核）
mtd read/write/erase
md / md.b / md.l    内存读
mw                  内存写（探测 UART 地址就靠它）
setenv / saveenv / printenv
reset
tftpboot
loadx / loady / loadb
bootm
cp.b
fdt addr / fdt print
nand
submpasswd
swsfmd
```

**没有 `bootz`，也没有 `go`。** 只有 `bootm`，所以镜像必须包一层 legacy uImage 头。

## 关键环境变量

```
bootcmd=zxboot          <- 必须是这样，否则无限复位
bootdelay=1
fdtcontroladdr=5f72a540
```

### 踩过的坑：bootcmd 被重置

故障现象：上电后 `Wrong Image Format for bootm command` 反复复位。

根因：`bootcmd` 被重置成 `bootm 0x200000`——少了"NAND 读内核到内存"这一步，
直接拿 flash 上的裸数据当镜像。

修复：

```
setenv bootcmd zxboot
saveenv
reset
```

## 串口上传（XMODEM）

```
=> loadx 0x46ff0000
```

要点：

- 协议用 **CRC 模式**，每包 1024 字节（XMODEM-1K），4.5MB 镜像约 11 分钟
- 起始地址必须 **128 字节对齐**
- 传输完成后 U-Boot 会打印
  `xyzModem - CRC mode, 0(SOH)/1952(STX)/0(CAN) packets, 0 retries` 与 `## Total Size`
- **两个分段之间必须等回 `=>` 再发下一条 `loadx`**，否则命令的第一个字符会被 U-Boot 的输出吞掉，
  后面的数据包会被当成命令行输入（现象是 `Unknown command '????8?/????Sc??so??'`）
- 大文件单次 `loadx` 会超时中断（实测 >2MB 后 xmodem 接收超时会退出），
  所以工具里实现了**按已确认偏移重连续传**

## 引导（关键）

```
setenv bootargs earlycon=zxic,0x94404004 ignore_loglevel
loadx 0x46ff0000
cp.b 0x5f72a540 0x47500000 0x799d      # 把 DTB 复制到镜像之后的独立地址
md.l 0x47500000 1                       # 验证魔数，应输出 edfe0dd0
bootm 0x46ff0000 - 0x47500000
```

三个必须知道的点：

1. `bootm` 走 legacy 路径时**不会**自动把 DTB 放进 r2，必须用第三参数显式传
2. 直接传 `fdtcontroladdr`（U-Boot 自己那份）会让 U-Boot 在 `ft_board_setup` 之后的 fixup 阶段
   `data abort` 并复位 —— 必须先 `cp.b` 复制到独立地址
3. U-Boot 会打印 `Using Device Tree in place at 0x47500000, end 0x4750a99c`，
   接着 `ft_fixup_flash spi-nand0`，然后才是 `Starting kernel ...`

## legacy uImage 头

U-Boot 只认 legacy uImage：64 字节头 + 数据，头里 magich `0x27051956`，
`ih_load` / `ih_ep` 都填数据起始地址（本仓库用 `0x46ff0040`），
`ih_os=5`(Linux) / `ih_arch=2`(ARM) / `ih_type=2`(kernel) / `ih_comp=0`(none)。

生成工具：`tools/mk_uimg.py`。

## 已知不可用（别浪费时间）

| 尝试 | 结果 |
|---|---|
| `bootz` / `go` | `Unknown command` |
| 裸 zImage 直接 `bootm` | `Wrong Image Format` |
| `tftpboot` | 未验证可用（本机无管理权限绑 69 端口） |
| 网页触发重启 | 页面退化为 69 字节壳，POST 403 |
| 串口 Break + SysRq `b` | 不能让板子重启 |
| 原厂系统启动后串口敲命令 | 正常现象：日志有 `.close uart!`，控制台已关 |

## 复位行为

- `bx 0`（0 地址）→ 立即复位，2 秒回到 `=>`
- `bootm` 之后内核 hung 住：**不会**自动复位（看门狗不生效），需要断电
- 冷启动约 40 秒；停在 `Jump` 说明 DDR 没初始化好，断电 20 秒以上再来