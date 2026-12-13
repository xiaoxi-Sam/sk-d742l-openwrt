#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""SK-D742L / ZX279127S UART 工具

三个能力：
  1. --catch N      ：等 U-Boot 提示符（自动在 "Hit any key" 时连发空格打断引导）
  2. --chain FILE   ：用 XMODEM-1K 把文件传到 RAM，支持按已确认偏移断点续传
  3. --bootfdt ADDR ：bootm 并显式传入 DTB（legacy 镜像路径必须显式传）

依赖：pip install pyserial
"""
import argparse
import json
import os
import re
import sys
import threading
import time

import serial

LOG = None
BUF = bytearray()
LOCK = threading.Lock()


def log(msg):
    line = '[%s] %s' % (time.strftime('%H:%M:%S'), msg)
    print(line, flush=True)
    if LOG:
        with open(LOG, 'a', encoding='utf-8', errors='replace') as f:
            f.write(line + '\n')


def crc16(data):
    """XMODEM CRC16 (poly 0x1021, init 0)"""
    crc = 0
    for b in data:
        crc ^= (b << 8)
        for _ in range(8):
            crc = ((crc << 1) ^ 0x1021) & 0xffff if (crc & 0x8000) else (crc << 1) & 0xffff
    return crc


class Link:
    def __init__(self, port, baud):
        self.sp = serial.Serial(port, baud, timeout=0.05, write_timeout=30)
        self.alive = True
        self.t = threading.Thread(target=self._reader, daemon=True)
        self.t.start()

    def _reader(self):
        while self.alive:
            try:
                d = self.sp.read(4096)
            except Exception:
                break
            if d:
                with LOCK:
                    BUF.extend(d)
                if len(BUF) > 400000:
                    del BUF[:200000]
                if LOG:
                    try:
                        with open(LOG, 'ab') as f:
                            f.write(d)
                    except Exception:
                        pass

    def tail(self, n=0):
        with LOCK:
            return bytes(BUF[-n:]) if n else bytes(BUF)

    def clear(self):
        with LOCK:
            BUF.clear()

    def write(self, s, delay=0.010):
        """逐字符发送：一次写整行会被 U-Boot 吞字符"""
        for ch in s:
            self.sp.write(ch.encode() if isinstance(ch, str) else bytes([ch]))
            self.sp.flush()
            time.sleep(delay)

    def wait_for(self, needles, timeout):
        end = time.time() + timeout
        while time.time() < end:
            t = self.tail(4000)
            for nd in needles:
                if nd in t:
                    return nd
            time.sleep(0.05)
        return None


def catch_prompt(link, timeout):
    """等 U-Boot '=>'；看到 'Hit any key' 就连发空格阻止自动引导"""
    log('等待 U-Boot 提示符 ...')
    end = time.time() + timeout
    hit = False
    while time.time() < end:
        t = link.tail(6000)
        if b'Hit any key' in t and not hit:
            log('捕获 Hit any key -> 连发空格')
            hit = True
            for _ in range(60):
                link.sp.write(b' ')
                link.sp.flush()
                time.sleep(0.02)
        if b'=> ' in t[-600:] or t.rstrip().endswith(b'=>'):
            log('已抓到 => 提示符')
            return True
        if not hit:
            link.sp.write(b'\r')
            link.sp.flush()
        time.sleep(0.1)
    return False


def xmodem_send(link, data, addr, blk=1024, retries=3, max_reconnect=12):
    """XMODEM-1K 上传；超时自动从已确认偏移重连续传"""
    log('XMODEM-1K -> 0x%08x, %d bytes, %d blocks'
        % (addr, len(data), (len(data) + blk - 1) // blk))
    off = 0
    t_all = time.time()
    reconnects = 0

    while off < len(data):
        got = False
        for attempt in range(4):
            link.clear()
            link.write('\r')
            link.wait_for([b'=>'], 3)
            time.sleep(0.25)
            link.clear()
            link.write('loadx 0x%x\r' % (addr + off))
            if link.wait_for([b'C'], 6):
                got = True
                break
            log('未收到 C (%d/4) tail=%r' % (attempt + 1, link.tail(200)))
        if not got:
            log('loadx 无法进入接收状态，放弃')
            return False
        time.sleep(0.15)
        if off:
            log('  续传：从 +0x%x (0x%08x) 继续' % (off, addr + off))

        seq = 1
        t0 = time.time()
        fails = 0
        broke = False
        while off < len(data):
            payload = data[off:off + blk]
            if len(payload) < blk:
                payload += b'\x1a' * (blk - len(payload))
            pkt = bytes([0x02, seq & 0xff, 0xff - (seq & 0xff)]) + payload
            crc = crc16(payload)
            pkt += bytes([crc >> 8, crc & 0xff])
            link.clear()
            link.sp.write(pkt)
            link.sp.flush()
            r = link.wait_for([b'\x06', b'\x15', b'\x18'], 3)
            if r == b'\x06':
                off += blk
                seq = (seq + 1) & 0xff
                fails = 0
                if (off // blk) % 200 == 0:
                    el = time.time() - t0
                    log('  %d/%d 块  %.0f%%  %.1f KB/s'
                        % (off // blk, (len(data) + blk - 1) // blk,
                           off * 100.0 / len(data), off / 1024.0 / max(el, 0.001)))
                continue
            if r == b'\x18':
                log('收到 CAN，中止')
                return False
            fails += 1
            log('  块 %d %s (%d)' % (off // blk + 1, 'NAK' if r else '超时', fails))
            if fails >= retries:
                log('  本段超时，重连续传')
                broke = True
                break
            time.sleep(0.2)

        if broke:
            reconnects += 1
            if reconnects > max_reconnect:
                log('重连次数超限，放弃')
                return False
            continue

        # 发 EOT 收尾
        for _ in range(6):
            link.sp.write(b'\x04')
            link.sp.flush()
            if link.wait_for([b'\x06'], 2):
                log('传输完成 %.0f 秒，等提示符' % (time.time() - t_all))
                link.wait_for([b'=>'], 12)
                time.sleep(0.3)
                return True
            time.sleep(0.3)
        log('EOT 无 ACK，重连')
        reconnects += 1
        if reconnects > max_reconnect:
            return False

    return True


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('-p', '--port', default='COM3')
    ap.add_argument('-b', '--baud', type=int, default=115200)
    ap.add_argument('-l', '--log', default='uart.log')
    ap.add_argument('--catch', type=int, default=0, help='等提示符秒数')
    ap.add_argument('--chain', help='要上传的文件')
    ap.add_argument('--base', type=lambda x: int(x, 0), default=0x46ff0000)
    ap.add_argument('--chunk', type=lambda x: int(x, 0), default=0x1E8000)
    ap.add_argument('--tailfrom', type=lambda x: int(x, 0), default=0, help='从该偏移续传')
    ap.add_argument('--setcmd', default='', help='在 U-Boot 下执行的 setenv 命令')
    ap.add_argument('--precmd', default='', help='引导前命令，多个用 | 分隔')
    ap.add_argument('--bootfdt', type=lambda x: int(x, 0), default=0, help='bootm 的镜像地址')
    ap.add_argument('--fdtaddr', type=lambda x: int(x, 0), default=0, help='DTB 地址；0 则读 fdtcontroladdr')
    ap.add_argument('--bootwait', type=int, default=200)
    ap.add_argument('--jobfile', default='', help='JSON 作业文件，避免命令行空格问题')
    a = ap.parse_args()

    if a.jobfile:
        cfg = json.load(open(a.jobfile, encoding='utf-8'))
        base_dir = os.path.dirname(os.path.abspath(a.jobfile))
        for k, v in cfg.items():
            if k in ('base', 'chunk', 'tailfrom', 'bootfdt', 'fdtaddr'):
                v = int(v, 16) if isinstance(v, str) and v.lower().startswith('0x') else int(v)
            if k in ('chain', 'log') and isinstance(v, str) and not os.path.isabs(v):
                v = os.path.join(base_dir, v)
            setattr(a, k, v)

    global LOG
    LOG = a.log
    link = Link(a.port, a.baud)
    log('串口 %s @%d 打开（独占中）' % (a.port, a.baud))

    if a.catch:
        ok = catch_prompt(link, a.catch)
        log('catch=%s' % ok)
        if not ok:
            return 1

    if a.setcmd:
        time.sleep(0.4)
        link.clear()
        link.write('printenv bootargs\r')
        time.sleep(0.9)
        log('原 bootargs: %r' % link.tail(400))
        link.clear()
        link.write(a.setcmd + '\r')
        time.sleep(0.9)
        link.clear()
        link.write('printenv bootargs\r')
        time.sleep(0.9)
        log('现 bootargs: %r' % link.tail(400))

    if a.chain:
        data = open(a.chain, 'rb').read()
        off = a.tailfrom
        if off:
            log('从偏移 0x%x 开始补传' % off)
        while off < len(data):
            part = data[off:off + a.chunk]
            log('分段 %d: 0x%08x 起 %d 字节' % (off // a.chunk + 1, a.base + off, len(part)))
            if not xmodem_send(link, part, a.base + off):
                log('分段 %d 失败' % (off // a.chunk + 1))
                return 3
            off += a.chunk
        log('全部分段发送完成，共 %d 字节' % len(data))

    if a.bootfdt:
        if not catch_prompt(link, a.catch or 600):
            log('未抓到提示符，放弃')
            return 4
        for c in [x for x in a.precmd.split('|') if x.strip()]:
            link.clear()
            link.write(c.strip() + '\r')
            time.sleep(1.2)
            txt = link.tail(600).decode('latin1', 'replace')
            log('cmd[%s] -> %r' % (c.strip(), txt[-220:]))
            time.sleep(0.4)
        if a.fdtaddr:
            fdt = a.fdtaddr
            log('使用指定 fdt=0x%08x' % fdt)
        else:
            link.clear()
            link.write('printenv fdtcontroladdr\r')
            time.sleep(1.0)
            txt = link.tail(1200).decode('latin1', 'replace')
            m = re.findall(r'fdtcontroladdr=([0-9a-fA-F]+)', txt)
            if not m:
                log('没读到 fdtcontroladdr：%r' % txt[-160:])
                return 5
            fdt = int(m[-1].replace('0x', ''), 16) if m[-1].startswith('0x') else int(m[-1], 16)
            log('fdtcontroladdr=0x%08x' % fdt)
        link.clear()
        cmd = 'bootm 0x%x - 0x%x' % (a.bootfdt, fdt)
        link.write(cmd + '\r')
        log('已发 %s  抓 %d 秒' % (cmd, a.bootwait))
        t0 = time.time()
        while time.time() - t0 < a.bootwait:
            time.sleep(1)

    link.alive = False
    try:
        link.sp.close()
    except Exception:
        pass
    log('结束')
    return 0


if __name__ == '__main__':
    sys.exit(main())