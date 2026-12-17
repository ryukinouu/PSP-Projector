"""Check that every kernel import of a PRX resolves on firmware 6.60/6.61 under ARK-4.

Usage: python check_imports.py <file.prx> <ARK-4 checkout> <uOFW checkout> [known-good.prx]

For each import the script applies ARK-4's NID translation table (as the
firmware loader would) and then looks the result up in uOFW's export tables,
which list the real 6.60 NIDs, and in the list of firmware 6.60 libraries
that ARK-4 ships (contrib/psplibdoc_660.xml). As a last resort an import is
compared against the imports of a PRX that is known to load on the target PSP.
"""
import glob
import hashlib
import os
import re
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from prx_imports import imports


def ark_tables(ark):
    src = open(os.path.join(ark, "core/systemctrl/src/nid_660_data.c"), encoding="utf-8", errors="replace").read()
    tables = {}
    for m in re.finditer(r"static NidResolverEntry (\w+)_nid\[\] = \{(.*?)\n\};", src, re.S):
        pairs = re.findall(r"\{\s*0x([0-9A-Fa-f]+),\s*0x([0-9A-Fa-f]+),?\s*\}", m.group(2))
        tables[m.group(1)] = {int(a, 16): int(b, 16) for a, b in pairs}
    return tables


def name_nid(name):
    return struct.unpack("<I", hashlib.sha1(name.encode()).digest()[:4])[0]


def export_tables(root):
    libs = {}
    for path in glob.glob(os.path.join(root, "**", "exports.exp"), recursive=True):
        text = open(path, encoding="utf-8", errors="replace").read()
        for m in re.finditer(r"PSP_EXPORT_START\((\w+),.*?\)(.*?)PSP_EXPORT_END", text, re.S):
            nids = libs.setdefault(m.group(1), {})
            for f in re.finditer(r"PSP_EXPORT_FUNC_NID\((\w+),\s*0x([0-9A-Fa-f]+)\)", m.group(2)):
                nids[int(f.group(2), 16)] = f.group(1)
            for f in re.finditer(r"PSP_EXPORT_FUNC(?:_HASH)?\((\w+)\)", m.group(2)):
                nids[name_nid(f.group(1))] = f.group(1)
    return libs


def libdoc_tables(path):
    libs = {}
    if not os.path.exists(path):
        return libs
    text = open(path, encoding="utf-8", errors="replace").read()
    for m in re.finditer(r"<LIBRARY>(.*?)</LIBRARY>", text, re.S):
        name = re.search(r"<NAME>([^<]+)</NAME>", m.group(1))
        if not name:
            continue
        nids = libs.setdefault(name.group(1), {})
        for f in re.finditer(r"<FUNCTION>\s*<NID>0x([0-9A-Fa-f]+)</NID>\s*<NAME>([^<]+)</NAME>", m.group(1)):
            nids[int(f.group(1), 16)] = f.group(2)
    return libs


def main():
    prx, ark, uofw = sys.argv[1:4]
    known = set(imports(sys.argv[4])) if len(sys.argv) > 4 else set()
    ark_nid = ark_tables(ark)
    fw = export_tables(os.path.join(uofw, "src"))
    cfw = export_tables(os.path.join(ark, "core"))
    doc = libdoc_tables(os.path.join(ark, "contrib/psplibdoc_660.xml"))
    bad = 0
    for lib, nid in imports(prx):
        real = ark_nid.get(lib, {}).get(nid, nid)
        note = "" if real == nid else " -> 0x%08X (ARK table)" % real
        if lib in fw and real in fw[lib]:
            status, name = "ok   firmware 6.60", fw[lib][real]
        elif lib in cfw and real in cfw[lib]:
            status, name = "ok   ARK-4", cfw[lib][real]
        elif lib in doc and real in doc[lib]:
            status, name = "ok   6.60 library list", doc[lib][real]
        elif (lib, nid) in known:
            status, name = "ok   same import as known-good PRX", "?"
        else:
            status, name = "FAIL not found", "?"
            bad += 1
        print("%-20s 0x%08X%s  %s  %s" % (lib, nid, note, status, name))
    print("%d unresolved import(s)" % bad)
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
