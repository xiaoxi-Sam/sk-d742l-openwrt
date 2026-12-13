/* ZXIC ZX279127S 调试串口
 * 该 SoC 的 UART 寄存器相对标准 PL011 整体 +4 字节，数据寄存器在 0x94404004，
 * 状态寄存器位置不标准，不能用 FR 轮询 -> 改为忙等。
 */
		.macro	addruart, rp, rv, tmp
		ldr	\rp, =0x94404004
		ldr	\rv, =0xf5109004
		.endm

		.macro	senduart, rd, rx
		str	\rd, [\rx]
		.endm

		.macro	waituartcts, rd, rx
		.endm

		.macro	waituarttxrdy, rd, rx
		mov	\rd, #0x7000
1001:		subs	\rd, \rd, #1
		bne	1001b
		.endm

		.macro	busyuart, rd, rx
		mov	\rd, #0x7000
1002:		subs	\rd, \rd, #1
		bne	1002b
		.endm
