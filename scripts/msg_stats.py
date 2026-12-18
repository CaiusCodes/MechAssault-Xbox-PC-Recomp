# mechassault-recomp (developers' tool, 2026-12-18): what the game's own messages look like in captures. Reads logs made
# with XBE_NETLOG=2 (xnet: in/out <port> <size> <hex>), splits each port-1000 datagram the way
# src/common/datagram_check.cpp does (packet kind 7: n messages with 10-bit lengths, then the block that holds them;
# bit 0: a second block), and prints per message type: how many, their lengths, and for each byte the values seen.
#   python scripts/msg_stats.py <log> [<log> ...] [--json out.json] [--type N]
import json
import re
import sys
from collections import defaultdict

LINE = re.compile(r"xnet: (in |out) (\d+) (\d+) ([0-9A-F ]+)$")


def block(d, at):
    if at >= len(d):
        return None
    length = d[at]
    at += 1
    if length & 0x80:
        if at >= len(d):
            return None
        length = (length & 0x7F) << 8 | d[at]
        at += 1
    if length > len(d) - at:
        return None
    return at, length


def split(d):
    """(kind, [messages], second block or None), or None when it is not in the game's shape."""
    if len(d) < 6 or (d[0] | d[1] << 8) != len(d) - 2:
        return None
    kind = 7 if d[5] & 0x0E else d[5] >> 4
    at, msgs, second = 6, [], None
    if kind in (1, 2):
        at += 2
    elif kind == 7:
        if len(d) < at + 3:
            return None
        n, high = d[at + 1], d[at + 2]
        at += 3
        if n < 1 or n > 4 or len(d) < at + n + 1:
            return None
        lens = [((high >> 2 * i) & 3) << 8 | d[at + i] for i in range(n)]
        at += n + 1
        b = block(d, at)
        if not b or b[1] != sum(lens):
            return None
        m = b[0]
        for L in lens:
            msgs.append(d[m:m + L])
            m += L
        at = b[0] + b[1]
    if d[5] & 1:
        b = block(d, at)
        if not b:
            return None
        second = d[b[0]:b[0] + b[1]]
        at = b[0] + b[1]
    return (kind, msgs, second) if at == len(d) else None


def main():
    args = sys.argv[1:]
    out_json = None
    only = None
    if "--json" in args:
        i = args.index("--json")
        out_json = args[i + 1]
        del args[i:i + 2]
    if "--type" in args:
        i = args.index("--type")
        only = int(args[i + 1])
        del args[i:i + 2]
    kinds = defaultdict(int)
    by_type = defaultdict(list)
    seconds = []
    bad = 0
    for path in args:
        for line in open(path, encoding="utf-8", errors="replace"):
            m = LINE.search(line.rstrip())
            if not m or m.group(2) != "1000":
                continue
            d = bytes.fromhex(m.group(4).replace(" ", ""))
            if len(d) != int(m.group(3)):
                continue  # cut short in the log
            s = split(d)
            if not s:
                bad += 1
                continue
            kinds[s[0]] += 1
            for msg in s[1]:
                by_type[msg[0]].append(msg)
            if s[2] is not None:
                seconds.append(s[2])
    print(f"datagrams by kind: {dict(kinds)}; not in shape: {bad}; second blocks: {len(seconds)}"
          f" (lengths {sorted(set(len(x) for x in seconds))[:20]})")
    summary = {}
    for t in sorted(by_type):
        if only is not None and t != only:
            continue
        msgs = by_type[t]
        lens = sorted(set(len(x) for x in msgs))
        print(f"type {t:2}: {len(msgs):6} messages, lengths {lens[:12]}{' ...' if len(lens) > 12 else ''}"
              f" (min {lens[0]}, max {lens[-1]})")
        cols = []
        for i in range(max(lens)):
            vals = sorted(set(x[i] for x in msgs if len(x) > i))
            cols.append(vals)
        if only is not None:
            for i, v in enumerate(cols):
                print(f"   byte {i:3}: {len(v):3} values {' '.join('%02X' % x for x in v[:16])}{' ...' if len(v) > 16 else ''}")
        summary[t] = {"count": len(msgs), "lengths": lens, "bytes": [[min(v), max(v), len(v)] for v in cols],
                      "samples": [x.hex() for x in msgs[:3]]}
    if out_json:
        json.dump(summary, open(out_json, "w"), indent=1)


if __name__ == "__main__":
    main()
