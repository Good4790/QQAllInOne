#!/usr/bin/env python3
"""把插件镜像嫁接进 QQAllInOneControlCore.dylib（标准形态版）。

目标形态（与普通 dylib 一致）：
  __TEXT(r-x) | __DATA_CONST(rw-) | __DATA(rw-) | __QQRC_T(r-x) | __QQRC_D(rw-) | __LINKEDIT(r--)
签名落在 __LINKEDIT 内，段命令按 vmaddr 升序排列。

做法：
 1. 在 __DATA 文件末尾（= __LINKEDIT fileoff）插入 S 字节，写入插件镜像；
 2. __LINKEDIT 的 vmaddr / fileoff 同步 +S；
 3. LC_DYLD_INFO / SYMTAB / DYSYMTAB / FUNCTION_STARTS / DATA_IN_CODE 里
    指向 __LINKEDIT 的文件偏移全部 +S；
 4. 在加载命令区里原地重排（不移动任何文件内容），在 __LINKEDIT 命令之前
    插入两个新段命令，并去掉旧的签名命令；
 5. 顶替 __mod_init_func 最后一条，使其指向插件入口（入口会代跑原入口）；
 6. 整文件 ad-hoc 重签。

用法: python3 graft2.py core.dylib plugin.macho out.dylib
"""
import struct, sys
sys.path.insert(0, __file__.rsplit("/", 1)[0])
import machosign as MS

LC_SEGMENT_64 = 0x19
LC_CODE_SIGNATURE = 0x1D
LC_SYMTAB = 0x2
LC_DYSYMTAB = 0xB
LC_DYLD_INFO = 0x22
LC_DYLD_INFO_ONLY = 0x80000022
LC_FUNCTION_STARTS = 0x26
LC_DATA_IN_CODE = 0x29
LC_DYLD_CHAINED_FIXUPS = 0x80000033
LC_DYLD_EXPORTS_TRIE = 0x80000034
PAGE = 0x1000


def align(v, a):
    return (v + a - 1) // a * a


def cmds_of(d):
    ncmds, sizeofcmds = struct.unpack_from("<II", d, 16)
    off, out = 32, []
    for _ in range(ncmds):
        cmd, csz = struct.unpack_from("<II", d, off)
        out.append((off, cmd, csz))
        off += csz
    return ncmds, sizeofcmds, out


def entry_off(img):
    for o, cmd, csz in cmds_of(img)[2]:
        if cmd == LC_SEGMENT_64 and img[o + 8:o + 24].rstrip(b"\x00") == b"__TEXT":
            nsects = struct.unpack_from("<I", img, o + 64)[0]
            for i in range(nsects):
                so = o + 72 + i * 80
                if img[so:so + 16].rstrip(b"\x00") == b"__text":
                    return struct.unpack_from("<Q", img, so + 32)[0]
    raise SystemExit("找不到镜像 __text")


def main(core_path, image_path, out_path):
    d = bytearray(open(core_path, "rb").read())
    img = open(image_path, "rb").read()
    ncmds, sizeofcmds, cmds = cmds_of(d)
    hdr_end = 32 + sizeofcmds

    le = None
    modinit = None
    for off, cmd, csz in cmds:
        if cmd == LC_SEGMENT_64:
            if d[off + 8:off + 24].rstrip(b"\x00") == b"__LINKEDIT":
                le = off
            nsects = struct.unpack_from("<I", d, off + 64)[0]
            for i in range(nsects):
                so = off + 72 + i * 80
                if d[so:so + 16].rstrip(b"\x00") == b"__mod_init_func":
                    addr, size, foff = struct.unpack_from("<QQI", d, so + 32)
                    modinit = (foff, size)
    assert le and modinit, "结构不符"
    le_va, le_vs, le_fo, le_fs = struct.unpack_from("<QQQQ", d, le + 24)

    # ---- 1. 插入镜像 ----
    S = align(len(img), PAGE)
    split = None
    for o, cmd, csz in cmds_of(img)[2]:
        if cmd == LC_SEGMENT_64 and img[o + 8:o + 24].rstrip(b"\x00") == b"__DATA":
            split = struct.unpack_from("<Q", img, o + 24)[0]
    if split is None:
        split = 0xC000
    split = split // PAGE * PAGE
    txt_va, txt_fo = le_va, le_fo
    dat_va, dat_fo = txt_va + split, txt_fo + split
    d[le_fo:le_fo] = bytearray(S)
    d[le_fo:le_fo + len(img)] = img

    # ---- 2. __LINKEDIT 同步后移 ----
    struct.pack_into("<Q", d, le + 24, le_va + S)
    struct.pack_into("<Q", d, le + 40, le_fo + S)

    # ---- 3. LINKEDIT 内偏移 +S ----
    for off, cmd, csz in cmds:
        if cmd in (LC_DYLD_INFO, LC_DYLD_INFO_ONLY):
            for pos in (8, 16, 24, 32, 40):
                v = struct.unpack_from("<I", d, off + pos)[0]
                if v:
                    struct.pack_into("<I", d, off + pos, v + S)
        elif cmd == LC_SYMTAB:
            for pos in (8, 16):
                v = struct.unpack_from("<I", d, off + pos)[0]
                struct.pack_into("<I", d, off + pos, v + S)
        elif cmd == LC_DYSYMTAB:
            for pos in (8, 16, 24, 32, 40, 48, 56, 64, 72):
                v = struct.unpack_from("<I", d, off + pos)[0]
                if v:
                    struct.pack_into("<I", d, off + pos, v + S)
        elif cmd in (LC_FUNCTION_STARTS, LC_DATA_IN_CODE,
                     LC_DYLD_CHAINED_FIXUPS, LC_DYLD_EXPORTS_TRIE):
            v = struct.unpack_from("<I", d, off + 8)[0]
            if v:
                struct.pack_into("<I", d, off + 8, v + S)

    # ---- 4. 重排加载命令（原地，不移动文件内容）----
    blobs = [(cmd, bytearray(d[off:off + csz])) for off, cmd, csz in cmds
             if cmd != LC_CODE_SIGNATURE]
    newsegs = []
    for nm, va, vs, fo, prot in ((b"__QQRC_T", txt_va, split, txt_fo, 5),
                                 (b"__QQRC_D", dat_va, S - split, dat_fo, 3)):
        blob = bytearray(72)
        struct.pack_into("<II16sQQQQiiII", blob, 0, LC_SEGMENT_64, 72, nm,
                         va, align(vs, PAGE), fo, vs, prot, prot, 0, 0)
        newsegs.append((LC_SEGMENT_64, blob))

    li = None
    for i, (cmd, blob) in enumerate(blobs):
        if cmd == LC_SEGMENT_64 and blob[8:24].rstrip(b"\x00") == b"__LINKEDIT":
            li = i
    assert li is not None
    final = blobs[:li] + newsegs + blobs[li:]

    pos = 32
    for cmd, blob in final:
        d[pos:pos + len(blob)] = blob
        pos += len(blob)
    if hdr_end > pos:
        d[pos:hdr_end] = bytearray(hdr_end - pos)
    struct.pack_into("<II", d, 16, len(final), pos - 32)

    # ---- 5. 顶替最后一个 __mod_init_func ----
    foff, size = modinit
    n = size // 8
    ents = list(struct.unpack_from("<%dQ" % n, d, foff))
    entry = txt_va + entry_off(img)
    ents[-1] = entry
    struct.pack_into("<%dQ" % n, d, foff, *ents)
    print("base %#x  entry %#x  S=%#x  ncmds=%d" % (txt_va, entry, S, len(final)))

    # 命令重排后 __LINKEDIT 命令位置变了，重新定位
    for off2, cmd2, csz2 in cmds_of(d)[2]:
        if cmd2 == LC_SEGMENT_64 and d[off2 + 8:off2 + 24].rstrip(b"\x00") == b"__LINKEDIT":
            le = off2
    # ---- 6. 量签名长度 -> 定 __LINKEDIT filesize/vmsize -> 正式签 ----
    probe = MS.sign(bytes(d), "QQAllInOne.dylib")
    sig_end = 0
    for off, cmd, csz in cmds_of(probe)[2]:
        if cmd == LC_CODE_SIGNATURE:
            o, sz = struct.unpack_from("<II", probe, off + 8)
            sig_end = o + sz
    le_fo_now = struct.unpack_from("<Q", d, le + 40)[0]
    new_fs = sig_end - le_fo_now
    struct.pack_into("<Q", d, le + 32, align(new_fs, PAGE))     # vmsize
    out = MS.sign(bytes(d), "QQAllInOne.dylib")
    open(out_path, "wb").write(out)
    print("size", len(out), MS.verify(out_path))
    print("BASE_VA=0x%x" % txt_va)


if __name__ == "__main__":
    main(sys.argv[1], sys.argv[2], sys.argv[3])
