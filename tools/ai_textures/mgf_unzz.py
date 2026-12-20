"""MechAssault .mgf archives on disc: a block table, then zlib blocks (the "ZZ" compression). unzz(path) -> bytes"""
import struct, sys, zlib


def unzz(data):
    magic, nblocks, size, _, bsize, tbytes = struct.unpack_from('<IIIIII', data, 4)
    if magic != 0xC5735A0F:
        return data  # already plain
    out = bytearray()
    for i in range(nblocks):
        off, n, crc = struct.unpack_from('<III', data, 0x20 + 12 * i)
        blk = data[off:off + n]
        out += zlib.decompress(blk) if n < bsize or blk[:1] == b'\x78' else blk
    return bytes(out[:size])


if __name__ == '__main__':
    d = unzz(open(sys.argv[1], 'rb').read())
    open(sys.argv[2], 'wb').write(d)
    print(len(d))
