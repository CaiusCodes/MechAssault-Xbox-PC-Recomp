"""mechassault-recomp: make_dlc.py <out folder> [options]: a made-up downloadable content package for the importer's
tests (sdk/runtime/core/dlc_import.h has the format), signed as a console signs it: for a hard disk key that is not
the port's. It holds no game content.

  --key HEX      the console's hard disk key, 32 hex digits (default: a made-up one; 00.. is the port's)
  --title HEX    the title ID (default 4D530017, MechAssault)
  --offer N      the offering number, the low half of the folder's name (default 0xF0)
  --name TEXT    its name in the names section (default "Test Pack")
  --package N    Package.ini's PackageNumber (default 60)
  --region N     the region flags (default 1, North America; 4 is Europe)
  --damage       one file no longer matches its hash
  --update       a title update as a community installer lays one out: a folder named u, no offering ID, and a
                 made-up default.xbe
"""
import argparse, hashlib, hmac, os, struct

p = argparse.ArgumentParser()
p.add_argument("out")
p.add_argument("--key", default="0123456789abcdeffedcba9876543210")
p.add_argument("--title", default="4D530017")
p.add_argument("--offer", type=lambda s: int(s, 0), default=0xF0)
p.add_argument("--name", default="Test Pack")
p.add_argument("--package", type=int, default=60)
p.add_argument("--region", type=lambda s: int(s, 0), default=1)
p.add_argument("--damage", action="store_true")
p.add_argument("--update", action="store_true")
a = p.parse_args()

title = int(a.title, 16)
key = bytes.fromhex(a.key)
folder = os.path.join(a.out, "u" if a.update else "%08X%08X" % (title, a.offer))
offer_lo, offer_hi = (0, 0) if a.update else (a.offer, title)
files = {
    "Package.ini": ("[PackageInfo]\r\nVersionNumber=1\r\nPackageNumber=%d\r\n" % a.package).encode(),
    "Test\\Notes.txt": b"made-up content for a test: not from any game\r\n" * 40,
    "Test\\Data.bin": bytes((i * 7 + 3) & 0xFF for i in range(70000)),
}
if a.update:
    files = {"default.xbe": b"made-up stand-in for a title update's executable: not from any game\r\n" * 20}
for name, data in files.items():
    path = os.path.join(folder, *name.split("\\"))
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "wb") as f:
        f.write(data)

# the table of contents: one whole-file range per file, signature i for file i, a balanced name tree whose root
# comes first (the XAPI starts at the tree's offset 0; 0 is no child)
names = sorted(files, key=lambda n: n.upper())
sigs = b"".join(hashlib.sha1(files[n]).digest() for n in names)


def node(name):
    data = files[name]
    return struct.pack("<HHHHI", 0, 0, 1, len(name), len(data)) + struct.pack("<II", 0, len(data)) + \
        struct.pack("<H", names.index(name)) + name.encode()


tree = bytearray()


def build(lo, hi):
    if lo >= hi:
        return 0
    mid = (lo + hi) // 2
    at = len(tree)
    tree.extend(node(names[mid]))
    left, right = build(lo, mid), build(mid + 1, hi)
    struct.pack_into("<HH", tree, at, left, right)
    return at


build(0, len(names))
toc = struct.pack("<III", len(names), 0, 12 + len(sigs)) + sigs + bytes(tree)
text = ("﻿[Default]\r\nName=%s\r\n[EN]\r\nName=%s\r\n" % (a.name, a.name)).encode("utf-16-le")

size = 0x88
names_at, toc_at = size, size + len(text)
head = bytearray(size)
struct.pack_into("<IIIIIIII", head, 0x14, 0x46534358, size, 1, 1, title, offer_lo, offer_hi, a.region)
struct.pack_into("<II", head, 0x34, names_at, len(text))
head[0x3C:0x50] = hashlib.sha1(text).digest()
struct.pack_into("<II", head, 0x50, toc_at, len(toc))
head[0x58:0x6C] = hashlib.sha1(toc).digest()
k = hmac.new(key, struct.pack("<I", title), hashlib.sha1).digest()
head[0:20] = hmac.new(k, bytes(head[0x14:size]), hashlib.sha1).digest()
with open(os.path.join(folder, "ContentMeta.xbx"), "wb") as f:
    f.write(bytes(head) + text + toc)

if a.damage:
    with open(os.path.join(folder, "Test", "Data.bin"), "r+b") as f:
        f.seek(1234)
        f.write(b"\x00")
print(folder)
