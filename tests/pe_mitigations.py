"""Check a Windows executable's exploit mitigation flags.

python -I tests/pe_mitigations.py out/build/<dir>/MechAssault.exe

Fails (exit 1) unless the image has ASLR with high entropy, DEP, Control Flow Guard (the flag and a function
table), CET shadow stack compatibility and a stack cookie in its load configuration.
"""
import struct
import sys

IMAGE_DLLCHARACTERISTICS = {
    0x0020: "HIGH_ENTROPY_VA",
    0x0040: "DYNAMIC_BASE",
    0x0100: "NX_COMPAT",
    0x4000: "GUARD_CF",
}
IMAGE_DEBUG_TYPE_EX_DLLCHARACTERISTICS = 20
IMAGE_DLLCHARACTERISTICS_EX_CET_COMPAT = 0x01
IMAGE_GUARD_CF_INSTRUMENTED = 0x00000100
IMAGE_GUARD_CF_FUNCTION_TABLE_PRESENT = 0x00000400


def read_image(path):
    d = open(path, "rb").read()
    pe = struct.unpack_from("<I", d, 0x3C)[0]
    if d[pe:pe + 4] != b"PE\0\0":
        raise SystemExit(f"{path}: not a PE image")
    nsec = struct.unpack_from("<H", d, pe + 6)[0]
    opt_size = struct.unpack_from("<H", d, pe + 20)[0]
    opt = pe + 24
    if struct.unpack_from("<H", d, opt)[0] != 0x20B:
        raise SystemExit(f"{path}: not a 64-bit image")
    sections = []
    for i in range(nsec):
        _, vsize, va, rsize, raw = struct.unpack_from("<8sIIII", d, opt + opt_size + 40 * i)
        sections.append((va, max(vsize, rsize), raw))

    def offset(rva):
        for va, size, raw in sections:
            if va <= rva < va + size:
                return rva - va + raw
        return None

    return d, opt, offset


def check(path):
    d, opt, offset = read_image(path)
    found = {}
    dllch = struct.unpack_from("<H", d, opt + 70)[0]
    for bit, name in IMAGE_DLLCHARACTERISTICS.items():
        found[name] = bool(dllch & bit)
    dirs = opt + 112
    dbg_rva, dbg_size = struct.unpack_from("<II", d, dirs + 6 * 8)
    found["CET_COMPAT"] = False
    if dbg_rva:
        o = offset(dbg_rva)
        for i in range(dbg_size // 28):
            _, _, _, _, typ, size, _, ptr = struct.unpack_from("<IIHHIIII", d, o + 28 * i)
            if typ == IMAGE_DEBUG_TYPE_EX_DLLCHARACTERISTICS and size >= 4:
                found["CET_COMPAT"] = bool(struct.unpack_from("<I", d, ptr)[0] & IMAGE_DLLCHARACTERISTICS_EX_CET_COMPAT)
    lc_rva, _ = struct.unpack_from("<II", d, dirs + 10 * 8)
    found["SECURITY_COOKIE"] = found["CFG_TABLE"] = False
    if lc_rva:
        o = offset(lc_rva)
        size = struct.unpack_from("<I", d, o)[0]
        if size >= 0x60:
            found["SECURITY_COOKIE"] = struct.unpack_from("<Q", d, o + 0x58)[0] != 0
        if size >= 0x94:
            table, count = struct.unpack_from("<QQ", d, o + 0x80)
            flags = struct.unpack_from("<I", d, o + 0x90)[0]
            found["CFG_TABLE"] = bool(
                flags & IMAGE_GUARD_CF_INSTRUMENTED and flags & IMAGE_GUARD_CF_FUNCTION_TABLE_PRESENT and table and count)
            found["CFG_FUNCTIONS"] = count
    return found


def main():
    if len(sys.argv) < 2:
        raise SystemExit(__doc__)
    bad = 0
    for path in sys.argv[1:]:
        found = check(path)
        missing = [k for k, v in found.items() if k != "CFG_FUNCTIONS" and not v]
        print(f"{path}: " + ", ".join(f"{k}={v}" for k, v in found.items()))
        if missing:
            print(f"  missing: {', '.join(missing)}")
            bad = 1
    sys.exit(bad)


if __name__ == "__main__":
    main()
