#!/usr/bin/env python3
"""The room relay's end-to-end test with test players (tools/README.md), on this PC only.

Needs a local signalling Worker with the room relay on and loopback candidates allowed (local tests only):
  npx wrangler dev --local --port 8790 --var ADDRESS_SECRET:local --var WS_RELAY:on --var LOCAL_TEST_LOOPBACK:allow
and out/build/game/online/online_peer.exe.

  python -I online/tools/wsrelay_peers.py [--server ws://127.0.0.1:8790] [--seconds 20] [--players 4]

The host and the last player are Direct, the others Private: every pair with a Private member must go through the
room ("room" both ends, no WebRTC, so no address), the Direct pair over WebRTC, all with no loss. Writes
out/wsrelay/*.out|*.err and prints a verdict; exit 1 on any problem.
"""
import argparse, json, pathlib, subprocess, sys, time

ROOT = pathlib.Path(__file__).resolve().parents[2]
EXE = ROOT / "out" / "build" / "game" / "online" / "online_peer.exe"
OUT = ROOT / "out" / "wsrelay"


def last(path, prefix):
    lines = [l for l in path.read_text(encoding="utf-8", errors="replace").splitlines() if l.startswith(prefix)]
    return lines[-1][len(prefix):].strip() if lines else None


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--server", default="ws://127.0.0.1:8790")
    ap.add_argument("--seconds", type=float, default=20)
    ap.add_argument("--players", type=int, default=4)
    a = ap.parse_args()
    assert a.server.startswith("ws://127.0.0.1:"), "local test servers only"
    OUT.mkdir(parents=True, exist_ok=True)
    n = a.players
    privacy = ["direct"] + ["private"] * (n - 2) + ["direct"]
    names = [f"P{i + 1}{'d' if p == 'direct' else 'p'}" for i, p in enumerate(privacy)]
    procs, room = [], None
    for i in range(n):
        out, err = OUT / f"{names[i]}.out", OUT / f"{names[i]}.err"
        args = [str(EXE), "--server", a.server, "--name", names[i], "--privacy", privacy[i], "--expect", str(n - 1),
                "--seconds", str(a.seconds), "--linger", str(3 + n - i), "--rate", "20", "--bind", "127.0.0.1",
                "--ports", f"{52000 + 100 * i}-{52099 + 100 * i}", "--unsafe-loopback"]
        args += ["--host"] if i == 0 else ["--join", room]
        procs.append((subprocess.Popen(args, stdout=out.open("w"), stderr=err.open("w")), out, err))
        if i == 0:
            for _ in range(150):
                room = last(out, "ROOM ") if out.exists() else None
                if room or procs[0][0].poll() is not None:
                    break
                time.sleep(0.1)
            if not room:
                print("the host got no room:", out.read_text())
                return 1
        time.sleep(0.3)
    problems, reports = [], []
    for (p, out, err), name, priv in zip(procs, names, privacy):
        try:
            code = p.wait(a.seconds + 90)
        except subprocess.TimeoutExpired:
            p.kill()
            code = -1
        text = last(out, "REPORT ")
        r = json.loads(text) if text else {}
        reports.append(r)
        if code != 0:
            problems.append(f"{name} exit {code} {r.get('failure', '')}")
        for peer in r.get("peers", []):
            other = privacy[names.index(peer["name"])] if peer["name"] in names else "?"
            relayed = priv == "private" or other == "private"
            kind = (peer["local"].split() or ["?"])[0], (peer["remote"].split() or ["?"])[0]
            if not peer["open"]:
                problems.append(f"{name}->{peer['name']} not open")
            if relayed and kind != ("room", "room"):
                problems.append(f"{name}->{peer['name']} should go through the room, went {kind}")
            if not relayed and "room" in kind:
                problems.append(f"{name}->{peer['name']} is a Direct pair but went through the room")
            if peer["lossPercent"] > 0:
                problems.append(f"{name}->{peer['name']} lost {peer['lossPercent']:.2f}%")
        # a Private player's own log names no address but the stand-ins
        if priv == "private":
            log = err.read_text(encoding="utf-8", errors="replace")
            if "candidate" in log.lower() or "127.0.0.1" in log:
                problems.append(f"{name}'s log mentions a candidate or an address")
    for r in reports:
        print(r.get("name"), r.get("privacy"), [(p["name"], p["remote"], p["messagesReceived"], round(p["lossPercent"], 2))
                                                for p in r.get("peers", [])])
    print("PROBLEMS" if problems else "ok", *problems, sep="\n  ")
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main())
