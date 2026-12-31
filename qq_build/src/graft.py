#!/usr/bin/env python3
"""把插件镜像嫁接进 QQAllInOneControlCore.dylib：新增一个 rwx 段、顶替第 24 个
__mod_init_func 入口（代跑原初始化器），然后整文件重签。

用法: python3 graft.py core.dylib plugin.macho out.dylib
"""
import struct, sys
sys.path.insert(0, __file__.rsplit("/", 1)[0])
import machosign as MS

LC_SEGMENT_64 = 0x19
PAGE = 0x1000


def align(v, a):
    return (v + a - 1) // a * a


def parse_cmds(d):
    ncmds, sizeofcmds = struct.unpack_from("<II", d, 16)
    off, out = 32, []
    for _ in range(ncmds):
        cmd, cmdsize = struct.unpack_from("<II", d, off)
        out.append((off, cmd, cmdsize))
        off += cmdsize
    return ncmds, sizeofcmds, out


def main(core_path, image_path, out_path):
    d = bytearray(open(core_path, "rb").read())
    img = open(image_path, "rb").read()

    ncmds, sizeofcmds, cmds = parse_cmds(d)
    linkedit = None
    modinit = None
    sig_cmd = None
    max_vend = 0
    for off, cmd, cmdsize in cmds:
        if cmd == LC_SEGMENT_64:
            name = d[off + 8:off + 24].rstrip(b"\x00").decode()
            vmaddr, vmsize = struct.unpack_from("<QQ", d, off + 24)
            max_vend = max(max_vend, vmaddr + vmsize)
            if name == "__LINKEDIT":
                linkedit = off
            nsects = struct.unpack_from("<I", d, off + 64)[0]
            for i in range(nsects):
                so = off + 72 + i * 80
                sect = d[so:so + 16].rstrip(b"\x00").decode()
                if sect == "__mod_init_func":
                    addr, size, foff = struct.unpack_from("<QQI", d, so + 32)
                    modinit = (foff, size, addr)
        elif cmd == 0x1D:
            sig_cmd = (off, cmdsize)

    assert linkedit and modinit, "结构不符"
    foff, size, addr = modinit
    n_entries = size // 8
    ents = list(struct.unpack_from("<%dQ" % n_entries, d, foff))
    print("mod_init entries", n_entries, "last", hex(ents[-1]))

    # 1. 删除原 LC_CODE_SIGNATURE，为新增段腾命令空间
    if sig_cmd:
        off, cmdsize = sig_cmd
        end = 32 + sizeofcmds
        d[off:end] = d[off + cmdsize:end] + bytearray(cmdsize)
        ncmds -= 1
        sizeofcmds -= cmdsize

    # 2. 计算新段（放在 __LINKEDIT 之后，全段可读写执行）
    base_va = align(max_vend, PAGE)
    img_pad = align(len(img), PAGE)
    vmsize = align(img_pad, PAGE)

    cmd_off = 32 + sizeofcmds
    if cmd_off + 72 > 0x4000:
        raise SystemExit("load command 区空间不足")
    struct.pack_into("<II16sQQQQiiII", d, cmd_off,
                     LC_SEGMENT_64, 72, b"__QQRC", base_va, vmsize,
                     0, img_pad, 7, 7, 0, 0x0)
    ncmds += 1
    sizeofcmds += 72
    struct.pack_into("<II", d, 16, ncmds, sizeofcmds)

    # 3. 顶替最后一个 __mod_init_func（代跑原入口在源码里完成）
    new_off = len(d)
    fileoff = align(new_off, PAGE)
    struct.pack_into("<Q", d, cmd_off + 40, fileoff)      # fileoff

    # 镜像自己 __text 的 addr（镜像 __TEXT vmaddr = 0）
    text_off = None
    for _, cmd, cmdsize in parse_cmds(img)[2]:
        if cmd == LC_SEGMENT_64 and img[_ + 8:_ + 24].rstrip(b"\x00") == b"__TEXT":
            nsects = struct.unpack_from("<I", img, _ + 64)[0]
            for i in range(nsects):
                so = _ + 72 + i * 80
                if img[so:so + 16].rstrip(b"\x00") == b"__text":
                    text_off = struct.unpack_from("<Q", img, so + 32)[0]
    entry = base_va + (text_off if text_off is not None else 0x5578)
    print("graft base", hex(base_va), "entry", hex(entry), "fileoff", hex(fileoff))
    ents[-1] = entry
    struct.pack_into("<%dQ" % n_entries, d, foff, *ents)

    # 4. 追加镜像
    d += bytearray(fileoff - len(d))
    d += img + bytearray(img_pad - len(img))

    # 5. 把 __LINKEDIT 收回到新段起始之前，避免文件范围重叠
    le_fileoff, le_vmsize = struct.unpack_from("<QQ", d, linkedit + 40)
    new_fsize = fileoff - le_fileoff
    struct.pack_into("<Q", d, linkedit + 48, new_fsize)
    if le_vmsize < new_fsize:
        struct.pack_into("<Q", d, linkedit + 32, align(new_fsize, PAGE))

    # 6. 先试签一次拿到签名长度，再把 __QQRC 的 filesize 扩大到包含签名，
    #    使 LC_CODE_SIGNATURE 落在某个段内（ldid 的正常形态），最后正式签名。
    probe = MS.sign(bytes(d), "QQAllInOne.dylib", le_limit=fileoff)
    pn, ps = struct.unpack_from("<II", probe, 16)
    dsz = None
    for o, c, cs in parse_cmds(probe)[2]:
        if c == 0x1D:
            dsz = struct.unpack_from("<I", probe, o + 12)[0]
    img_region = fileoff - cmd_off * 0  # noqa
    seg_fs = (fileoff - struct.unpack_from("<Q", d, cmd_off + 40)[0]) + dsz
    seg_fs = img_pad + dsz
    struct.pack_into("<I", d, cmd_off + 48, seg_fs)          # filesize (int32 前半)
    struct.pack_into("<Q", d, cmd_off + 32, align(seg_fs, PAGE))   # vmsize
    # filesize 是 64 位字段，重写一次确保正确
    struct.pack_into("<Q", d, cmd_off + 48, seg_fs)

    out = MS.sign(bytes(d), "QQAllInOne.dylib", le_limit=fileoff)
    open(out_path, "wb").write(out)
    print("size", len(out), MS.verify(out_path))
    print("BASE_VA=0x%x" % base_va)


if __name__ == "__main__":
    main(sys.argv[1], sys.argv[2], sys.argv[3])
