#!/usr/bin/env python3
"""检查索尼 ARW 的实际 RAW 位深。

同时看两处：
  1) TIFF 标签 0x7000 SonyRawFileType（只是相机写入的声明，可能和实际数据不符）
  2) 未压缩 RAW 原始像素码值的步长（stride）：
     - stride=1 且码值跨度超过 13-bit -> 真 14-bit
     - stride=4/16 等（码值全是 4 或 16 的倍数）-> 实际只有 12-bit，只是放在 16-bit 容器里

用法:
    python3 check_arw_bit.py 照片1.ARW [照片2.ARW ...]
"""
import math
import struct
import sys

RAW_TYPE = {
    0: "Sony Uncompressed 14-bit RAW (标签声明)",
    1: "Sony Uncompressed 12-bit RAW (标签声明)",
    2: "Sony Compressed RAW (有损压缩)",
    3: "Sony Lossless Compressed RAW (无损压缩)",
    4: "Sony Lossless Compressed RAW 2",
    6: "Sony Compressed RAW 2",
}
TSIZE = {1: 1, 2: 1, 3: 2, 4: 4, 5: 8, 7: 1, 9: 4, 10: 8, 11: 4, 12: 8}


class Tiff:
    def __init__(self, data):
        self.d = data
        if data[:2] == b"II":
            self.e = "<"
        elif data[:2] == b"MM":
            self.e = ">"
        else:
            raise ValueError("不是 TIFF/ARW 文件")
        if struct.unpack_from(self.e + "H", data, 2)[0] != 42:
            raise ValueError("TIFF 魔数不对")
        self.ifd0 = struct.unpack_from(self.e + "I", data, 4)[0]

    def read_ifd(self, off):
        d, e = self.d, self.e
        n = struct.unpack_from(e + "H", d, off)[0]
        out = {}
        for i in range(n):
            p = off + 2 + i * 12
            tag, typ, cnt = struct.unpack_from(e + "HHI", d, p)
            size = TSIZE.get(typ, 1) * cnt
            raw = d[p + 8:p + 8 + size] if size <= 4 else d[struct.unpack_from(e + "I", d, p + 8)[0]:][:size]
            if typ == 3:
                vals = list(struct.unpack_from(e + "%dH" % cnt, raw))
            elif typ == 4:
                vals = list(struct.unpack_from(e + "%dI" % cnt, raw))
            elif typ == 1:
                vals = list(raw)
            elif typ == 5:
                vals = [struct.unpack_from(e + "II", raw, j * 8) for j in range(cnt)]
            else:
                vals = []
            out[tag] = (typ, cnt, vals, raw)
        return out, struct.unpack_from(e + "I", d, off + 2 + n * 12)[0]


def first(ifd, tag):
    return ifd[tag][2][0] if tag in ifd and ifd[tag][2] else None


def inspect(path):
    d = open(path, "rb").read()
    t = Tiff(d)
    ifd0, _ = t.read_ifd(t.ifd0)

    print(f"\n== {path} ==")

    # 找 SonyRawFileType 0x7000（IFD0 或子 IFD）
    raw_type = None
    for off in [t.ifd0] + (ifd0.get(0x14A, (0, 0, [], b""))[2] or []):
        try:
            x, _ = t.read_ifd(off)
            if 0x7000 in x:
                raw_type = x[0x7000][2][0]
                break
        except Exception:
            pass
    if raw_type is not None:
        print(f"  标签 0x7000 SonyRawFileType={raw_type}: {RAW_TYPE.get(raw_type, '未知')}")

    # 找未压缩 RAW 的 SubIFD
    subs = ifd0.get(0x14A, (0, 0, [], b""))[2] or []
    sub = None
    for off in subs:
        try:
            x, _ = t.read_ifd(off)
            if first(x, 0x103) == 1 and first(x, 0x111) is not None and first(x, 0x117) is not None:
                sub = x
                break
        except Exception:
            pass
    if sub is None:
        print("  没找到未压缩 RAW 数据（可能是压缩 RAW，无法用此方法判断实际位深）。")
        return

    w, h = first(sub, 0x100), first(sub, 0x101)
    bits = first(sub, 0x102)
    off, nbytes = first(sub, 0x111), first(sub, 0x117)
    print(f"  RAW 图像尺寸 {w}x{h}，容器 {nbytes} 字节，BitsPerSample 标签={bits}")
    if nbytes != w * h * 2:
        print("  RAW 数据不是 16-bit 容器，跳过码值分析。")
        return

    vals = []
    stepx, stepy = max(1, w // 64), max(1, h // 64)
    for y in range(0, h, stepy):
        for x in range(0, w, stepx):
            p = off + (y * w + x) * 2
            vals.append(struct.unpack_from("<H", d, p)[0])
    uniq = sorted(set(vals))
    stride = 0
    for i in range(1, len(uniq)):
        stride = math.gcd(stride, uniq[i] - uniq[i - 1])
    span = max(vals) - min(vals)
    print(f"  原始码值：最小 {min(vals)}，最大 {max(vals)}，码值步长 stride={stride}，低位分布={sorted(set(v & 0xF for v in vals))}")

    if stride == 1 and span > 8191 and max(vals) <= 16383:
        print("  结论：实际为 14-bit RAW（码值连续、跨度超过 13-bit 范围）")
    elif stride in (4, 16):
        print(f"  结论：实际为 12-bit RAW（码值按 {stride} 倍步进，只用了 12 位有效精度）")
    else:
        print("  结论：无法确定（码值特征不明确）")


if __name__ == "__main__":
    if len(sys.argv) < 2:
        print("用法: python3 check_arw_bit.py 照片.ARW [更多.ARW ...]")
        sys.exit(1)
    for f in sys.argv[1:]:
        inspect(f)
