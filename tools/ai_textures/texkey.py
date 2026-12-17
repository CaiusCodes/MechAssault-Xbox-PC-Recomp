"""The runtime's texture keys in Python, bit for bit (sdk/runtime/gpu/shaders.cpp Hash, texture.cpp LevelSize,
texturedumper.cpp Key, AiKey): the bytes key (level 0 bytes + format, width, height) that AI textures' list holds, and the
key with a P8 texture's palette (a dump's name). Checked against XBE_KEYLOG runs (ai_textures_scan.py --keylog)."""
import struct

M64 = (1 << 64) - 1
K0, K1 = 0x9E3779B97F4A7C15, 0xE7037ED1A0B428DB
FNV = 1469598103934665603
PALETTE_BYTES = 256 * 4


def _mix(a, b):
    r = a * b
    return (r & M64) ^ (r >> 64)


def hash64(data, h=FNV):
    b = bytes(data)
    n = len(b)
    seed = h ^ K0
    i = 0
    while i + 16 <= n:
        x, y = struct.unpack_from('<QQ', b, i)
        seed = _mix(x ^ K1, y ^ seed)
        i += 16
    r = n - i
    if r:
        if r >= 8:
            x = struct.unpack_from('<Q', b, i)[0]
            y = struct.unpack_from('<Q', b, n - 8)[0]
        else:
            x = int.from_bytes(b[i:] + bytes(8 - r), 'little')
            y = 0
        seed = _mix(x ^ K1, y ^ seed ^ r)
    return _mix(seed ^ K0, n ^ K1)


# XDK D3DFORMAT: (name, bits per texel or bytes per 4x4 block * 8 / 16, swizzled, compressed, linear)
FORMATS = {
    0x00: ('L8', 8, True, False), 0x01: ('AL8', 8, True, False), 0x02: ('A1R5G5B5', 16, True, False),
    0x03: ('X1R5G5B5', 16, True, False), 0x04: ('A4R4G4B4', 16, True, False), 0x05: ('R5G6B5', 16, True, False),
    0x06: ('A8R8G8B8', 32, True, False), 0x07: ('X8R8G8B8', 32, True, False), 0x0B: ('P8', 8, True, False),
    0x0C: ('DXT1', 8, False, True), 0x0E: ('DXT3', 16, False, True), 0x0F: ('DXT5', 16, False, True),
    0x19: ('A8', 8, True, False), 0x1A: ('A8L8', 16, True, False), 0x28: ('V8U8', 16, True, False),
    0x29: ('R8B8', 16, True, False), 0x32: ('L16', 16, True, False), 0x33: ('V16U16', 32, True, False),
    0x38: ('R5G5B5A1', 16, True, False),
    # linear: rows of pitch bytes (the runtime's LevelSize is pitch * height)
    0x11: ('LIN_R5G6B5', 16, False, False), 0x12: ('LIN_A8R8G8B8', 32, False, False),
    0x1D: ('LIN_A4R4G4B4', 16, False, False), 0x1E: ('LIN_X8R8G8B8', 32, False, False),
}
LINEAR = {0x11, 0x12, 0x1D, 0x1E}


def linear_pitch(fmt, w):
    """a linear texture's row bytes as the console lays them out: 64 byte aligned"""
    return (w * FORMATS[fmt][1] // 8 + 63) & ~63


def level_size(fmt, w, h, level=0, depth=1):
    _, bits, _, comp = FORMATS[fmt]
    if fmt in LINEAR:
        return linear_pitch(fmt, w) * h
    w, h, z = max(w >> level, 1), max(h >> level, 1), max(depth >> level, 1)
    if comp:
        return max(1, (w + 3) // 4) * max(1, (h + 3) // 4) * bits * z
    return w * h * z * bits // 8


def bytes_key(fmt, w, h, level0):
    """the key without the palette (kAiKnown's entries); level0 is at least level_size bytes"""
    n = level_size(fmt, w, h)
    k = hash64(level0[:n], hash64(struct.pack('<III', fmt, w, h)))
    return k or 1


def palette_key(bkey, palette):
    """a P8 texture's key with its palette (256 D3DCOLORs, 1 KiB): its dump's name"""
    k = hash64(bytes(palette)[:PALETTE_BYTES], bkey)
    return k or 1


def ai_key(key, scale):
    """texturedumper.cpp AiKey: the name of an AI image in textures/ai/<2x|4x>/ ("AIT2", the scale)"""
    k = hash64(struct.pack('<II', 0x41495432, scale), key)
    return k or 2
