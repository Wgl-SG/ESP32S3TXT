#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
把图片打包成固件的加密相册区（vault.bin），烧到 0x320000。

用法：
    python3 vault_pack.py -k 你的字母密钥 -o vault.bin 图1.jpg 图2.png ...

依赖：pip install pillow pycryptodome

产物就是 1 MB 的一整块 flash 镜像，烧录偏移 0x320000（factory 分区内偏移 0x300000）。
固件里没有任何密钥常量：密钥由你给的字母串 + 镜像里的 salt 现场派生，
所以换密钥只要重新打包、重新烧这一块，固件不用动。
"""
import argparse
import hashlib
import hmac
import os
import struct
import sys

from PIL import Image
from Crypto.Cipher import AES

MAGIC = 0x31544C56          # "VLT1"
VER = 1
REGION = 0x100000           # 1 MB
HDR_SZ = 64
ENT_SZ = 72
ENT_MAX = 8
PAYLOAD_OFF = 0x1000
MAX = 6                     # 实际最多放 6 张 320x240
W, H = 320, 240
ITERS = 15000


def fit_rgb(img):
    """等比缩放后补黑边，输出 320x240 RGB 原始像素"""
    img = img.convert("RGB")
    img.thumbnail((W, H), Image.LANCZOS)
    canvas = Image.new("RGB", (W, H), (0, 0, 0))
    canvas.paste(img, ((W - img.width) // 2, (H - img.height) // 2))
    return canvas


def to_rgb565(raw):
    """RGB888 -> RGB565 小端（LVGL 在 16 位色深下就是这个字节序）"""
    out = bytearray(len(raw) // 3 * 2)
    j = 0
    for i in range(0, len(raw), 3):
        r, g, b = raw[i], raw[i + 1], raw[i + 2]
        v = ((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3)
        out[j] = v & 0xFF
        out[j + 1] = (v >> 8) & 0xFF
        j += 2
    return bytes(out)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("-k", "--key", required=True, help="字母密钥（区分大小写，固件键盘只发大写）")
    ap.add_argument("-o", "--out", default="vault.bin")
    ap.add_argument("-i", "--iters", type=int, default=ITERS)
    ap.add_argument("--dump-plain", help="把解密前的原始像素 dump 到该目录，供主机自测比对")
    ap.add_argument("images", nargs="+")
    a = ap.parse_args()

    key = a.key.upper().encode()
    if len(a.images) > MAX:
        sys.exit(f"最多 {MAX} 张")

    salt = os.urandom(16)
    k64 = hashlib.pbkdf2_hmac("sha256", key, salt, a.iters, 64)
    k_enc, k_mac = k64[:32], k64[32:]

    region = bytearray(b"\xff" * REGION)
    off = PAYLOAD_OFF
    ents = []

    for idx, path in enumerate(a.images):
        im = fit_rgb(Image.open(path))
        plain = to_rgb565(im.tobytes())
        pad = (-len(plain)) % 16
        data = plain + b"\x00" * pad

        iv = os.urandom(16)
        ct = AES.new(k_enc, AES.MODE_CBC, iv).encrypt(data)
        mac = hmac.new(k_mac, iv + struct.pack("<HH", W, H) + ct, hashlib.sha256).digest()

        if off + len(ct) > REGION:
            sys.exit("超出 1 MB 空间")

        region[off:off + len(ct)] = ct
        name = ("IMG%02d" % (idx + 1)).encode()
        ents.append(struct.pack("<IIHH", off, len(ct), W, H) + iv + mac + name.ljust(12, b"\x00"))
        if a.dump_plain:
            os.makedirs(a.dump_plain, exist_ok=True)
            with open(os.path.join(a.dump_plain, "img%02d.raw" % (idx + 1)), "wb") as f:
                f.write(plain)
        print("  %-28s -> off=0x%06X len=%d" % (os.path.basename(path), off, len(ct)))
        off += (len(ct) + 0xFFF) & ~0xFFF

    hdr = struct.pack("<IHHI", MAGIC, VER, len(ents), a.iters) + salt + b"\x00" * 36
    region[0:HDR_SZ] = hdr
    for i, e in enumerate(ents):
        region[HDR_SZ + i * ENT_SZ: HDR_SZ + (i + 1) * ENT_SZ] = e

    with open(a.out, "wb") as f:
        f.write(region)
    print(f"\n{len(ents)} 张，{os.path.getsize(a.out)} B -> {a.out}")
    print(f"salt={salt.hex()}  iters={a.iters}  密钥={a.key}")
    print("烧录偏移：0x320000")


if __name__ == "__main__":
    main()