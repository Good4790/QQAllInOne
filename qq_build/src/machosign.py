#!/usr/bin/env python3
"""轻量 Mach-O 后处理：去掉 LC_LOAD_DYLINKER、写入/重写 ad-hoc 代码签名。

用法: python3 machosign.py in.dylib out.dylib [identifier]
"""
import hashlib
import struct
import sys

LC_SEGMENT_64 = 0x19
LC_LOAD_DYLINKER = 0xE
LC_CODE_SIGNATURE = 0x1D
CSMAGIC_EMBEDDED_SIGNATURE = 0xFADE0CC0
CSMAGIC_CODEDIRECTORY = 0xFADE0C02
CS_ADHOC = 0x00000002


def align(v, a):
    return (v + a - 1) // a * a


def strip_dylinker(data):
    ncmds, sizeofcmds = struct.unpack_from("<II", data, 16)
    off, end = 32, 32 + sizeofcmds
    while off < end:
        cmd, cmdsize = struct.unpack_from("<II", data, off)
        if cmd == LC_LOAD_DYLINKER:
            rest = bytearray(data[off + cmdsize:end])
            data[off:end] = rest + bytearray(cmdsize)
            ncmds -= 1
            sizeofcmds -= cmdsize
            struct.pack_into("<II", data, 16, ncmds, sizeofcmds)
            return data, ncmds, sizeofcmds
        off += cmdsize
    return data, ncmds, sizeofcmds


LC_LOAD_DYLIB = 0xC
LC_LOAD_WEAK_DYLIB = 0x80000018


def add_dep(data, path, weak=False):
    """在 load commands 末尾追加一条 LC_LOAD_DYLIB（路径字符串内联在命令尾部）。"""
    data = bytearray(data)
    ncmds, sizeofcmds = struct.unpack_from("<II", data, 16)
    name = path.encode() + b"\x00"
    cmdsize = align(24 + len(name), 8)
    cmd_off = 32 + sizeofcmds
    if cmd_off + cmdsize > 0x4000:
        raise SystemExit("load command 区空间不足")
    struct.pack_into("<IIIIII", data, cmd_off,
                     LC_LOAD_WEAK_DYLIB if weak else LC_LOAD_DYLIB, cmdsize,
                     24, 2, 0x10000, 0x10000)
    data[cmd_off + 24:cmd_off + 24 + len(name)] = name
    struct.pack_into("<II", data, 16, ncmds + 1, sizeofcmds + cmdsize)
    return data


def find_linkedit(data, ncmds):
    off = 32
    for _ in range(ncmds):
        cmd, cmdsize = struct.unpack_from("<II", data, off)
        if cmd == LC_SEGMENT_64:
            name = data[off + 8:off + 24].rstrip(b"\x00").decode()
            if name == "__LINKEDIT":
                return off
        off += cmdsize
    return None


def build_codedirectory(code_limit, ident, n_pages, req_blob):
    """按 ldid 的输出形态构造 CodeDirectory：flags=0，2 个特殊槽（1 空、2 requirements）。"""
    ident_b = ident.encode() + b"\x00"
    special = 64                      # slot2 + slot1
    hash_off = align(88 + len(ident_b), 8) + special
    total = hash_off + n_pages * 32

    cd = bytearray(total)
    struct.pack_into(">IIIIIIIII", cd, 0,
                     CSMAGIC_CODEDIRECTORY, total, 0x20400, 0x0,
                     hash_off, 88, 2, n_pages, code_limit)
    cd[36] = 32          # hashSize
    cd[37] = 2           # hashType = SHA256
    cd[38] = 0           # platform
    cd[39] = 12          # pageSize = 4096
    # 44 scatterOffset / 48 teamOffset / 52 spare3 / 56 codeLimit64 / 64..88 execSeg* 全 0
    cd[88:88 + len(ident_b)] = ident_b
    cd[hash_off - 64:hash_off - 32] = hashlib.sha256(req_blob).digest()   # slot 2
    return cd, hash_off, n_pages


def sign(data, ident, le_limit=None):
    data = bytearray(data)
    data, ncmds, sizeofcmds = strip_dylinker(data)
    ncmds, sizeofcmds = struct.unpack_from("<II", data, 16)

    code_limit = align(len(data), 16)
    data += bytearray(code_limit - len(data))
    n_pages = (code_limit + 4095) // 4096

    req_blob = struct.pack(">III", 0xFADE0C01, 12, 0)     # 空 requirement 集
    cd, hash_off, _ = build_codedirectory(code_limit, ident, n_pages, req_blob)

    cd_off = 12 + 8 * 2
    req_off = align(cd_off + len(cd), 4)
    blob = bytearray(align(req_off + len(req_blob), 16))
    struct.pack_into(">III", blob, 0, CSMAGIC_EMBEDDED_SIGNATURE, len(blob), 2)
    struct.pack_into(">II", blob, 12, 0, cd_off)
    struct.pack_into(">II", blob, 20, 2, req_off)
    blob[cd_off:cd_off + len(cd)] = cd
    blob[req_off:req_off + len(req_blob)] = req_blob
    datasize = len(blob)

    cmd_off = 32 + sizeofcmds
    if cmd_off + 16 > 0x4000:
        raise SystemExit("load command 区空间不足")
    struct.pack_into("<IIII", data, cmd_off, LC_CODE_SIGNATURE, 16, code_limit, datasize)
    struct.pack_into("<II", data, 16, ncmds + 1, sizeofcmds + 16)

    le = find_linkedit(data, ncmds + 1)
    if le is None:
        raise SystemExit("找不到 __LINKEDIT")
    fileoff = struct.unpack_from("<Q", data, le + 40)[0]
    end = le_limit if le_limit else (code_limit + datasize)
    struct.pack_into("<Q", data, le + 48, end - fileoff)

    for i in range(n_pages):
        start = i * 4096
        chunk = bytes(data[start:min(start + 4096, code_limit)])
        cd[hash_off + i * 32:hash_off + i * 32 + 32] = hashlib.sha256(chunk).digest()

    blob[cd_off:cd_off + len(cd)] = cd
    data += blob
    return bytes(data)


def verify(path):
    data = open(path, "rb").read()
    ncmds, sizeofcmds = struct.unpack_from("<II", data, 16)
    off = 32
    sig = None
    for _ in range(ncmds):
        cmd, cmdsize = struct.unpack_from("<II", data, off)
        if cmd == LC_CODE_SIGNATURE:
            sig = struct.unpack_from("<II", data, off + 8)
        off += cmdsize
    if not sig:
        return "no signature"
    dataoff, datasize = sig
    magic, length, count = struct.unpack_from(">III", data, dataoff)
    btype, boff = struct.unpack_from(">II", data, dataoff + 12)
    cd = dataoff + boff
    (cdmagic, cdlen, ver, flags, hashoff, identoff, nspecial, ncode,
     climit) = struct.unpack_from(">IIIIIIIII", data, cd)
    ident = data[cd + identoff:data.index(b"\x00", cd + identoff)].decode()
    ok = True
    for i in range(ncode):
        chunk = data[i * 4096:min((i + 1) * 4096, climit)]
        if data[cd + hashoff + i * 32:cd + hashoff + i * 32 + 32] != hashlib.sha256(chunk).digest():
            ok = False
            break
    return f"magic={magic:#x} cd={cdmagic:#x} ver={ver:#x} flags={flags:#x} ident={ident} pages={ncode} climit={climit:#x} hashes_ok={ok}"


if __name__ == "__main__":
    if len(sys.argv) < 3:
        raise SystemExit(__doc__)
    src, dst = sys.argv[1], sys.argv[2]
    ident = sys.argv[3] if len(sys.argv) > 3 else "QQAllInOneControl.dylib"
    raw = open(src, "rb").read()
    if len(sys.argv) > 4:
        raw = bytes(add_dep(raw, sys.argv[4], weak=len(sys.argv) > 5 and sys.argv[5] == "weak"))
    out = sign(raw, ident)
    open(dst, "wb").write(out)
    print(verify(dst))
