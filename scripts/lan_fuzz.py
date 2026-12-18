# mechassault-recomp (developers' defensive test only, 2026-12-18): fuzz LAN / Virtual LAN on this PC, loopback only.
# Rounds of: two copies (--instance 3 hosts, 4 joins) set up a Destruction game through the game's own menus
# (scripts/lan_tests.py), then a third loopback address (127.0.0.5) sends broken datagrams to both copies' System Link
# ports (21000 the game, 21001 the games list) in Staging and then in the match. Each round records whether a copy
# died or its log shows a guest fault. The mutations and seeds are those of the earlier harness
# (.local/hardening/runs/tools/fuzz_sl2.py): captured game datagrams, bit flips, lying lengths, extreme values,
# truncation, splices, noise. Nothing leaves 127.0.0.0/8.
#
#   python -I scripts/lan_fuzz.py <test folder (absolute)> <out folder> <minutes> [seed] [seeds.json]
import json
import os
import random
import re
import shutil
import socket
import struct
import sys
import threading
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from online_harness import Copy, Timeout  # noqa: E402
import online_tests as T  # noqa: E402
import lan_tests as L  # noqa: E402

FAULT = re.compile(r"guest ret|error: (exception|  in guest|  read |  write )|int3|assert", re.I)
TARGETS = [("127.0.0.3", 21000), ("127.0.0.3", 21001), ("127.0.0.4", 21000), ("127.0.0.4", 21001)]


class Fuzzer:
    def __init__(self, rng, seeds):
        self.rng, self.seeds = rng, seeds
        self.sent = 0
        self.stop = threading.Event()
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.sock.bind(("127.0.0.5", 0))

    def mutate(self, d):
        rng, d = self.rng, bytearray(d)
        k = rng.randrange(10)
        if k >= 8 and len(d) >= 2:  # the 16-bit length (datagram size - 2): lie about it
            d[0:2] = struct.pack("<H", rng.choice([0, 1, len(d) - 3, len(d) - 1, len(d), len(d) + 1, 0x7FFF, 0x8000,
                                                   0xFFFF, rng.randrange(65536)]) & 0xFFFF)
            if rng.random() < 0.5 and len(d) > 4:
                d[rng.randrange(2, len(d))] = rng.choice([0x00, 0xFF, 0x80, rng.randrange(256)])
        elif k == 0 and d:  # flip bits
            for _ in range(rng.randint(1, 8)):
                d[rng.randrange(len(d))] ^= 1 << rng.randrange(8)
        elif k == 1 and d:  # extreme bytes (lengths, counts, indexes)
            for _ in range(rng.randint(1, 4)):
                d[rng.randrange(len(d))] = rng.choice([0x00, 0x01, 0x7F, 0x80, 0xFE, 0xFF])
        elif k == 2 and len(d) >= 4:  # extreme 32-bit fields
            i = rng.randrange(len(d) - 3)
            d[i:i + 4] = struct.pack("<I", rng.choice([0, 0xFFFFFFFF, 0x7FFFFFFF, 0x80000000, 0x10000, 0xFFFF]))
        elif k == 3 and d:  # truncate
            d = d[:rng.randrange(len(d))]
        elif k == 4:  # extend
            d += bytes(rng.randrange(256) for _ in range(rng.choice([1, 16, 200, 1200])))
        elif k == 5 and len(d) > 2 and self.seeds:  # splice two seeds
            o = rng.choice(self.seeds)
            cut = rng.randrange(len(d))
            d = d[:cut] + o[rng.randrange(len(o) or 1):]
        elif k == 6 and d:  # duplicate a chunk
            a = rng.randrange(len(d))
            b = min(len(d), a + rng.randint(1, 32))
            d = d[:b] + d[a:b] * rng.randint(2, 30) + d[b:]
        else:  # noise
            d = bytearray(rng.randrange(256) for _ in range(rng.choice([0, 1, 2, 4, 8, 17, 37, 94, 300, 1400])))
        return bytes(d[:1472])

    def run(self):
        while not self.stop.is_set():
            base = self.rng.choice(self.seeds) if self.seeds and self.rng.random() < 0.85 else b""
            try:
                self.sock.sendto(self.mutate(base), self.rng.choice(TARGETS))
                self.sent += 1
            except OSError:
                pass
            time.sleep(0.004)


def faults(c):
    c.read()
    return [l.strip()[:200] for l in c.lines if FAULT.search(l)]


def drop_count(c):
    c.read()
    return sum(1 for l in c.lines if "xnet: dropped" in l)


def main():
    root, out, minutes = sys.argv[1], sys.argv[2], float(sys.argv[3])
    seed = int(sys.argv[4]) if len(sys.argv) > 4 else 1
    seeds = []
    if len(sys.argv) > 5 and os.path.exists(sys.argv[5]):
        seeds = [bytes.fromhex(h) for h in json.load(open(sys.argv[5]))]
    rng = random.Random(seed)
    run = T.Run(out)
    run.say(f"seed {seed}, {len(seeds)} seed datagrams, {minutes} minutes")
    end = time.time() + 60 * minutes
    results = []
    rnd = 0
    while time.time() < end:
        rnd += 1
        host = Copy(root, 3, "host")
        join = Copy(root, 4, "join")
        fz = Fuzzer(rng, seeds)
        th = threading.Thread(target=fz.run, daemon=True)
        r = {"round": rnd, "setup": "ok"}
        try:
            host.start()
            time.sleep(1.0)
            join.start()
            T.to_lan(host, run)
            T.to_lan(join, run)
            time.sleep(1.0)
            L.host_new_game(host, run, rights=1)
            L.join_listed(join, run)
            time.sleep(1.0)
            th.start()
            time.sleep(60)  # fuzzing in Staging
            r["staging_alive"] = [host.alive(), join.alive()]
            if all(r["staging_alive"]):
                try:
                    L.start_match_all(host, [join], run, timeout=60)
                    r["match"] = "started"
                except Timeout as e:
                    r["match"] = f"did not start: {e}"
                t = time.time() + 120
                while time.time() < t and host.alive() and join.alive():
                    for c in (host, join):
                        c.hold("ly", 1500, 30000)
                        c.hold("rt", 600)
                    time.sleep(2.0)
        except Timeout as e:
            r["setup"] = f"failed: {e}"
        finally:
            fz.stop.set()
            r["sent"] = fz.sent
            r["alive"] = [host.alive(), join.alive()]
            r["faults"] = faults(host)[:5] + faults(join)[:5]
            r["drops"] = [drop_count(host), drop_count(join)]
            host.stop()
            join.stop()
            if not all(r["alive"]) or r["faults"]:
                keep = os.path.join(out, f"round{rnd}")
                os.makedirs(keep, exist_ok=True)
                for c in (host, join):
                    if os.path.exists(c.logfile):
                        shutil.copy(c.logfile, keep)
        run.say(json.dumps(r))
        results.append(r)
    bad = [r for r in results if not all(r["alive"]) or r["faults"]]
    total = sum(r["sent"] for r in results)
    run.say(f"{len(results)} rounds, {total} datagrams sent, {len(bad)} with a death or a guest fault")
    json.dump(results, open(os.path.join(out, "results.json"), "w"), indent=1)
    sys.exit(1 if bad else 0)


if __name__ == "__main__":
    main()
