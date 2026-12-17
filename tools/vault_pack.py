#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
把图片打包成固件的加密相册区（vault.bin v2），烧到 0x320000。

用法：
    python3 vault_pack.py -k 你的字母密钥 -o vault.bin 图1.jpg 图2.png ...

依赖：pip install pillow pycryptodome

v2 与 v1 的区别：
  * 相册区从 1 MB 扩到 2 MB（factory 内偏移 0x300000，绝对地址 0x320000 ~ 0x520000）
  * 每张图先缩到 640×480 存成 JPEG（质量可调），再加密 —— 20 张只占几百 KB
  * 条目表 32 条，多了 fmt 字段（0 = 裸 RGB565，1 = JPEG）

固件里没有任何密钥常量：密钥由字母串 + 镜像里的 salt 现场派生，
换密钥只要重新打包、重烧这一块，固件不用动。
"""
import argparse
import hashlib
import hmac
import io
import os
import struct
import sys

from PIL import Image
from Crypto.Cipher import AES

MAGIC = 0x32544C56          # "VLT2"
VER = 2
REGION = 0x200000           # 2 MB
HDR_SZ = 64
ENT_SZ = 72
ENT_MAX = 32
PAYLOAD_OFF = 0x1000
ITERS = 600000          # 默认 60 万轮（设备解锁约 0.25 s，爆破成本 ×40）
W, H = 640, 480             # 存 640×480，设备上 1× 看时 2×2 盒式平均降到 320×240
FMT_JPEG = 1


def fit(img):
    """等比缩放到 640×480 内并补黑边，返回 RGB 图"""
    img = img.convert("RGB")
    img.thumbnail((W, H), Image.LANCZOS)
    canvas = Image.new("RGB", (W, H), (0, 0, 0))
    canvas.paste(img, ((W - img.width) // 2, (H - img.height) // 2))
    return canvas


def encode_jpeg(img, quality):
    buf = io.BytesIO()
    # 必须是 baseline（progressive 的解码器不支持）
    img.save(buf, format="JPEG", quality=quality, optimize=True, progressive=False)
    return buf.getvalue()


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("-k", "--key", required=True, help="字母密钥（区分大小写，固件键盘只发大写）")
    ap.add_argument("-o", "--out", default="vault.bin")
    ap.add_argument("-i", "--iters", type=int, default=ITERS)
    ap.add_argument("-q", "--quality", type=int, default=82, help="JPEG 质量，默认 82")
    ap.add_argument("--dump-plain", help="把加密前的 JPEG 原文 dump 到该目录，供主机自测比对")
    ap.add_argument("--fp", default="", help="绑定到某台设备：填固件「设备信息」页上的 16 位十六进制指纹")
    ap.add_argument("--unbind", action="store_true", help="强制不绑定（--fp 的相反操作，默认就是不绑定）")
    ap.add_argument("images", nargs="+")
    a = ap.parse_args()

    key = a.key.upper().encode()
    if len(a.images) > ENT_MAX:
        sys.exit(f"最多 {ENT_MAX} 张")

    salt = os.urandom(16)
    k64 = hashlib.pbkdf2_hmac("sha256", key, salt, a.iters, 64)
    k_enc, k_mac = k64[:32], k64[32:]

    region = bytearray(b"\xff" * REGION)
    off = PAYLOAD_OFF
    ents = []

    for idx, path in enumerate(a.images):
        plain = encode_jpeg(fit(Image.open(path)), a.quality)
        data = plain + b"\x00" * ((-len(plain)) % 16)

        iv = os.urandom(16)
        ct = AES.new(k_enc, AES.MODE_CBC, iv).encrypt(data)
        mac = hmac.new(k_mac, iv + struct.pack("<HHH", W, H, FMT_JPEG) + ct, hashlib.sha256).digest()

        if off + len(ct) > REGION:
            sys.exit(f"超出 {REGION // 0x100000} MB 空间（已放 {idx} 张）")

        region[off:off + len(ct)] = ct
        name = ("IMG%02d" % (idx + 1)).encode()[:10]
        ents.append(struct.pack("<IIHHH", off, len(ct), W, H, FMT_JPEG)
                    + iv + mac + name.ljust(10, b"\x00"))
        if a.dump_plain:
            os.makedirs(a.dump_plain, exist_ok=True)
            with open(os.path.join(a.dump_plain, "img%02d.jpg" % (idx + 1)), "wb") as f:
                f.write(plain)
        print("  %-28s jpg=%6d ct=%6d off=0x%06X" % (os.path.basename(path), len(plain), len(ct), off))
        off += (len(ct) + 0xFFF) & ~0xFFF

    # rsv[0]=绑定标志，rsv[1..8]=设备指纹；全 0 表示未绑定，任何机器都能开
    fp = bytes.fromhex(a.fp.strip()) if a.fp.strip() else b""
    if fp and len(fp) != 8:
        raise SystemExit("--fp 必须是 16 位十六进制（8 字节）")
    rsv = (b"\x01" + fp + b"\x00" * (8 - len(fp))) if fp else b"\x00" * 34
    rsv = rsv + b"\x00" * (34 - len(rsv))
    hdr = (struct.pack("<IHHI", MAGIC, VER, len(ents), a.iters) + salt
           + struct.pack("<H", ENT_MAX) + rsv)
    assert len(hdr) == HDR_SZ, len(hdr)
    region[0:HDR_SZ] = hdr
    for i, e in enumerate(ents):
        assert len(e) == ENT_SZ, len(e)
        region[HDR_SZ + i * ENT_SZ: HDR_SZ + (i + 1) * ENT_SZ] = e

    with open(a.out, "wb") as f:
        f.write(region)
    used = off
    print(f"\n{len(ents)} 张，占 {used} B / {REGION} B（{used * 100 // REGION}%），文件 {os.path.getsize(a.out)} B -> {a.out}")
    print(f"salt={salt.hex()}  iters={a.iters}  密钥={a.key}"
          + (f"  已绑定 {fp.hex().upper()}" if fp else "  未绑定"))
    print("烧录偏移：0x320000")


if __name__ == "__main__":
    main()