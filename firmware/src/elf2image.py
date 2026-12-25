#!/usr/bin/env python3
# Build a real ESP8266 flash image (0xE9 header + segments) from an ELF.
# Mirrors esptool's "ELF -> image" conversion for the segments we use.
import struct, sys

def read_elf(path):
    d = open(path, "rb").read()
    assert d[:4] == b"\x7fELF", "not ELF"
    assert d[4] == 1, "not 32-bit"
    e_phoff = struct.unpack_from("<I", d, 0x1C)[0]
    e_phentsize = struct.unpack_from("<H", d, 0x2A)[0]
    e_phnum = struct.unpack_from("<H", d, 0x2C)[0]
    segs = []
    for i in range(e_phnum):
        off = e_phoff + i * e_phentsize
        p_type = struct.unpack_from("<I", d, off)[0]
        if p_type != 1:  # PT_LOAD
            continue
        p_offset = struct.unpack_from("<I", d, off + 4)[0]
        p_vaddr = struct.unpack_from("<I", d, off + 8)[0]
        p_filesz = struct.unpack_from("<I", d, off + 16)[0]
        p_memsz = struct.unpack_from("<I", d, off + 20)[0]
        if p_filesz == 0:
            continue
        segs.append((p_vaddr, d[p_offset:p_offset + p_filesz], p_memsz))
    return segs

def build(segs):
    n = len(segs)
    out = bytearray([0xE9, n, 0x00, 0x00])
    for addr, data, memsz in segs:
        out += struct.pack("<II", addr, len(data))
    for addr, data, memsz in segs:
        out += data
    # XOR checksum of all preceding bytes
    x = 0xEF
    for b in out:
        x ^= b
    out.append(x)
    return bytes(out)

if __name__ == "__main__":
    elf = sys.argv[1] if len(sys.argv) > 1 else "app.elf"
    outp = sys.argv[2] if len(sys.argv) > 2 else "app.img"
    segs = read_elf(elf)
    img = build(segs)
    open(outp, "wb").write(img)
    print("segments:", [(hex(a), len(d), hex(m)) for a, d, m in segs])
    print("wrote", outp, len(img), "bytes")
