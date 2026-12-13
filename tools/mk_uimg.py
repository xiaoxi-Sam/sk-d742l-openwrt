#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""把 zImage 包成 U-Boot legacy uImage

这块 U-Boot（2021.01-svn308776）没有 bootz、没有 go，只认 bootm + legacy 头。

用法：
    python mk_uimg.py zImage uimage.bin 0x46ff0040
"""
import struct
import sys
import time
import zlib

IH_MAGIC = 0x27051956
IH_OS_LINUX = 5
IH_ARCH_ARM = 2
IH_TYPE_KERNEL = 2
IH_COMP_NONE = 0


def make(src, out, load=0x46ff0040, entry=None, name=b'ZX279127S zImage'):
    data = open(src, 'rb').read()
    if entry is None:
        entry = load

    hdr = bytearray(64)
    struct.pack_into('>I', hdr, 0, IH_MAGIC)
    struct.pack_into('>I', hdr, 8, int(time.time()))          # 创建时间
    struct.pack_into('>I', hdr, 12, len(data))                # 数据大小
    struct.pack_into('>I', hdr, 16, load)                     # 加载地址
    struct.pack_into('>I', hdr, 20, entry)                    # 入口地址
    struct.pack_into('>I', hdr, 24, zlib.crc32(data) & 0xffffffff)  # 数据 CRC
    hdr[28] = IH_OS_LINUX
    hdr[29] = IH_ARCH_ARM
    hdr[30] = IH_TYPE_KERNEL
    hdr[31] = IH_COMP_NONE
    hdr[32:32 + len(name)] = name

    struct.pack_into('>I', hdr, 4, 0)                         # 头部 CRC 先清零
    hcrc = zlib.crc32(bytes(hdr)) & 0xffffffff
    struct.pack_into('>I', hdr, 4, hcrc)

    open(out, 'wb').write(bytes(hdr) + data)
    print('img=%s size=%d load=0x%08x entry=0x%08x dcrc=0x%08x hcrc=0x%08x'
          % (out, len(data) + 64, load, entry,
             zlib.crc32(data) & 0xffffffff, hcrc))


if __name__ == '__main__':
    a = sys.argv[1:]
    if len(a) < 2:
        print(__doc__)
        sys.exit(1)
    make(a[0], a[1], int(a[2], 0) if len(a) > 2 else 0x46ff0040)