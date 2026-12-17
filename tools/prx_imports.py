"""List the libraries and function NIDs a PSP PRX/ELF imports.

Usage: python prx_imports.py <file.prx|file.elf>
Prints one line per import:  <library> 0x<NID>
"""
import struct
import sys


def load(path):
    with open(path, "rb") as f:
        return f.read()


def sections(data):
    (shoff,) = struct.unpack_from("<I", data, 0x20)
    shentsize, shnum, shstrndx = struct.unpack_from("<HHH", data, 0x2E)
    raw = []
    for i in range(shnum):
        raw.append(struct.unpack_from("<IIIIIIIIII", data, shoff + i * shentsize))
    stroff = raw[shstrndx][4]
    out = []
    for name, typ, flags, addr, off, size, link, info, align, entsize in raw:
        end = data.index(b"\0", stroff + name)
        out.append((data[stroff + name:end].decode(), typ, addr, off, size))
    return out


def segments(data):
    (phoff,) = struct.unpack_from("<I", data, 0x1C)
    phentsize, phnum = struct.unpack_from("<HH", data, 0x2A)
    out = []
    for i in range(phnum):
        typ, off, vaddr, paddr, filesz, memsz, flags, align = struct.unpack_from(
            "<IIIIIIII", data, phoff + i * phentsize)
        if typ == 1:
            out.append((vaddr, off, filesz))
    return out


def imports(path):
    data = load(path)
    if data[:4] == b"~PSP":
        raise SystemExit("%s is encrypted/compressed (~PSP)" % path)
    if data[:4] != b"\x7fELF":
        raise SystemExit("%s is not an ELF file" % path)
    secs = sections(data)
    segs = segments(data)

    def v2o(vaddr):
        for va, off, size in segs:
            if va <= vaddr < va + size:
                return off + (vaddr - va)
        raise ValueError("address %08X not in file" % vaddr)

    stub = [s for s in secs if s[0] == ".lib.stub"]
    if not stub:
        raise SystemExit("no .lib.stub section in %s" % path)
    _, _, addr, off, size = stub[0]
    result = []
    pos = off
    while pos < off + size:
        name_addr, ver, attr, length, vcount, fcount, nid_addr, stub_addr = \
            struct.unpack_from("<IHHBBHII", data, pos)
        if length == 0:
            break
        no = v2o(name_addr)
        name = data[no:data.index(b"\0", no)].decode()
        nids = struct.unpack_from("<%dI" % fcount, data, v2o(nid_addr))
        for nid in nids:
            result.append((name, nid))
        pos += length * 4
    return result


if __name__ == "__main__":
    for lib, nid in imports(sys.argv[1]):
        print("%s 0x%08X" % (lib, nid))
