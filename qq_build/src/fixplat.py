#!/usr/bin/env python3
"""zig/lld 产出的 macOS dylib → iOS 形态，并剔除 lld 自带的 ad-hoc LC_CODE_SIGNATURE（避免重签后出现两条 0x1d）。"""
import sys, struct
src, dst = sys.argv[1], sys.argv[2]
d = bytearray(open(src, "rb").read())
ncmds, sizeofcmds = struct.unpack_from("<II", d, 16)
off, kept, dropped = 32, [], 0
for _ in range(ncmds):
    cmd, csz = struct.unpack_from("<II", d, off)
    if cmd == 0x1d:                      # 丢掉旧签名命令
        dropped += 1
    else:
        if cmd == 0x32:                  # BUILD_VERSION → iOS / minos 15.0 / sdk 16.4
            struct.pack_into("<III", d, off + 8, 2, 0xF0000, 0x100400)
        kept.append(bytes(d[off:off + csz]))
    off += csz
new = b"".join(kept)
hdr_end = 32 + sizeofcmds
struct.pack_into("<II", d, 16, len(kept), len(new))
d[32:32 + len(new)] = new
d[32 + len(new):hdr_end] = b"\0" * (hdr_end - 32 - len(new))
struct.pack_into("<i", d, 8, 0)      # cpusubtype → CPU_SUBTYPE_ARM64_ALL（与原版 Core 完全一致）
open(dst, "wb").write(d)
print("dropped %d LC_CODE_SIGNATURE, kept %d cmds, sizeofcmds %#x" % (dropped, len(kept), len(new)))
