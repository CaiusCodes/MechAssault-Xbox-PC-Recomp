"""mechassault-recomp: to2002.py <addr>...: Rev 1 (2003) addresses placed in the original 2002 release by the same code
matching xbe_match.py does the other way (Rev 1 the image searched from, 2002 the one searched). A code address is
placed where the masked bytes around it occur once in 2002; d:<addr> maps a data address by the masked u32s that
matched code holds side by side (exact, else by its nearest mapped neighbour); f:<addr> also reports how many bytes
of the function from there compare equal (masked) at the placed address."""
import contextlib, io, os, sys
root = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..")
os.environ.setdefault("XBE_OLD", os.path.join(root, "game_files/MechAssault (USA) (En,Fr,De) (Rev 1)/default.xbe"))
os.environ.setdefault("XBE_NEW", os.path.join(root, "game_files/MechAssault (USA, Europe) (En,Fr,De)/default.xbe"))
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
with contextlib.redirect_stdout(io.StringIO()):
    import xbe_match as m

def same_run(a, b, limit=0x400):
    oa, ob = a - m.olo, b - m.nlo
    n = 0
    while n < limit and oa + n < len(m.on) and ob + n < len(m.nn) and m.on[oa + n] == m.nn[ob + n]: n += 1
    return n

for arg in sys.argv[1:]:
    kind, _, v = arg.rpartition(":")
    a = int(v, 16)
    if kind == "d":
        b, how = m.mapdata(a)
        print(f"data {a:#08x} -> {b:#08x} ({how})" if b is not None else f"data {a:#08x} -> ? ({how})")
        continue
    b, how = m.locate(a)
    if b is None:
        print(f"code {a:#08x} -> ? ({how})"); continue
    extra = f", {same_run(a, b)} bytes equal from there" if kind == "f" else ""
    print(f"code {a:#08x} -> {b:#08x} ({how}{extra})")
