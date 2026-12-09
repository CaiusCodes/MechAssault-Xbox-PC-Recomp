#!/usr/bin/env python3
"""The proof of concept's end-to-end tests, on this PC only (tools/README.md).

Needs, already running:
  out/online/local_turn.exe                          the local relay and fake Cloudflare API
  npm run dev:local-relay      (in online/signal)    the signalling Worker on ws://127.0.0.1:8787
  npx wrangler dev --local --port 8789 --inspector-port 9230   (optional) a Worker with no relay
and the builds out/online (patched) and out/online-stock (ONLINE_STOCK_LIBJUICE=ON).

  python -I online/tools/poc_tests.py [scenario ...]

Writes out/poc/<scenario>/*.out|*.err and out/poc/results.json.
"""
import json
import os
import pathlib
import subprocess
import sys
import time
import urllib.request

ROOT = pathlib.Path(__file__).resolve().parents[2]
PATCHED = ROOT / "out" / "online"
STOCK = ROOT / "out" / "online-stock"
SERVER = "ws://127.0.0.1:8787"
NO_RELAY_SERVER = "ws://127.0.0.1:8789"
STATS = "http://127.0.0.1:8788/stats"
OUT = ROOT / "out" / "poc"
RELAY_PORTS = (53000, 53999)


def ports(i):
    return (52000 + 100 * i, 52099 + 100 * i)


def turn_stats():
    with urllib.request.urlopen(STATS, timeout=5) as r:
        return json.load(r)


def last_line(path, prefix):
    lines = [l for l in path.read_text(encoding="utf-8", errors="replace").splitlines() if l.startswith(prefix)]
    return lines[-1][len(prefix):].strip() if lines else None


class Player:
    def __init__(self, folder, name, privacy, index, exe=PATCHED / "online_peer.exe", extra=()):
        self.name, self.privacy, self.index = name, privacy, index
        self.exe, self.extra = exe, list(extra)
        self.out, self.err = folder / f"{name}.out", folder / f"{name}.err"
        self.proc = None

    def start(self, server, room, expect, seconds, linger, rate=20):
        p = ports(self.index)
        args = [str(self.exe), "--server", server, "--name", self.name, "--privacy", self.privacy,
                "--ports", f"{p[0]}-{p[1]}", "--expect", str(expect), "--seconds", str(seconds),
                "--linger", str(linger), "--rate", str(rate), "--bind", "127.0.0.1", *self.extra]
        args += ["--host"] if room is None else ["--join", room]
        self.proc = subprocess.Popen(args, stdout=self.out.open("w"), stderr=self.err.open("w"))

    def room(self, timeout=15):
        end = time.time() + timeout
        while time.time() < end:
            if self.proc.poll() is not None and not self.out.exists():
                return None
            room = last_line(self.out, "ROOM ") if self.out.exists() else None
            if room:
                return room
            if self.proc.poll() is not None:
                return None
            time.sleep(0.1)
        return None

    def finish(self, timeout=180):
        try:
            code = self.proc.wait(timeout)
        except subprocess.TimeoutExpired:
            self.proc.kill()
            code = -1
        text = last_line(self.out, "REPORT ")
        return code, json.loads(text) if text else {}


def refused_for_limit(player):
    text = last_line(player.out, "REPORT ") or ""
    return '"limit"' in text


def game(folder, specs, seconds=8, server=SERVER, rate=20, expect=None):
    """specs: [(name, privacy, extra, exe)]; the first hosts. Returns (players, codes, reports, relay bytes)."""
    folder.mkdir(parents=True, exist_ok=True)
    n = len(specs)
    want = n - 1 if expect is None else expect
    before = turn_stats()
    players = [Player(folder, name, privacy, i, exe or PATCHED / "online_peer.exe", extra)
               for i, (name, privacy, extra, exe) in enumerate(specs)]
    for attempt in range(6):
        players[0].start(server, None, want, seconds, linger=4 + n, rate=rate)
        room = players[0].room()
        if room:
            break
        players[0].finish(10)
        if not refused_for_limit(players[0]):
            raise RuntimeError(f"{folder.name}: the host was refused: {players[0].out.read_text()}")
        print(f"  ({folder.name}: hosting limit, waiting 16 s)")
        time.sleep(16)
    else:
        raise RuntimeError("hosting stayed limited")
    for i, p in enumerate(players[1:], 1):
        p.start(server, room, want, seconds, linger=4 + n - i, rate=rate)
        time.sleep(0.3)
    results = [p.finish() for p in players]
    after = turn_stats()
    return players, [c for c, _ in results], [r for _, r in results], relay_delta(before, after)


def relay_delta(before, after):
    old = {c["client"]: c for c in before["clients"]}
    total = {"toClientBytes": 0, "toClientPackets": 0, "toServerBytes": 0, "toServerPackets": 0, "clients": 0}
    for c in after["clients"]:
        o = old.get(c["client"], {})
        d = {k: c[k] - o.get(k, 0) for k in ("toClientBytes", "toClientPackets", "toServerBytes", "toServerPackets")}
        if any(d.values()):
            total["clients"] += 1
            for k, v in d.items():
                total[k] += v
    return total


def pairs_ok(reports, privacy_of):
    """Every member connected to every other; Private members only through the relay; the Direct side
    of a pair with a Private member sees only the relay's address."""
    problems = []
    for r in reports:
        me = r.get("me")
        for p in r.get("peers", []):
            if not p.get("open"):
                problems.append(f"{r['name']}->{p['name']} not open")
                continue
            local_type = p["local"].split()[0]
            remote_type, remote_address = p["remote"].split()[0], p["remote"].split()[-1]
            if privacy_of[me] == "private" and local_type != "relay":
                problems.append(f"{r['name']} (Private) -> {p['name']} local {p['local']}")
            if privacy_of.get(p["id"]) == "private":
                port = int(remote_address.rsplit(":", 1)[1])
                # The relay's address, whether it was signalled ("relay") or met first ("prflx").
                if not RELAY_PORTS[0] <= port <= RELAY_PORTS[1]:
                    problems.append(f"{r['name']} sees Private {p['name']} at {p['remote']}")
    return problems


def mesh_scenario(name, specs, seconds=8, rate=20, check_bandwidth=False):
    folder = OUT / name
    players, codes, reports, relay = game(folder, specs, seconds, rate=rate)
    privacy_of = {r.get("me"): r.get("privacy") for r in reports}
    problems = pairs_ok(reports, privacy_of)
    n = len(specs)
    for r, code in zip(reports, codes):
        if code != 0:
            problems.append(f"{r.get('name')} exit {code} {r.get('failure', '')}")
        if len(r.get("peers", [])) != n - 1:
            problems.append(f"{r.get('name')} has {len(r.get('peers', []))} peers, wants {n - 1}")
    loss = max((p["lossPercent"] for r in reports for p in r.get("peers", [])), default=0)
    seconds_run = max((r.get("seconds", 0) for r in reports), default=0)
    result = {"pass": not problems, "problems": problems, "maxLossPercent": loss, "relay": relay,
              "seconds": seconds_run, "pairs": [(r["name"], p["name"], p["local"], p["remote"], p["rttMs"])
                                                for r in reports for p in r.get("peers", [])]}
    return result


def s_direct():
    return mesh_scenario("direct", [("Host", "direct", [], None), ("Ann", "direct", [], None)])


def s_private():
    return mesh_scenario("private", [("Host", "private", [], None), ("Ann", "private", [], None)], seconds=10)


def s_mixed():
    return mesh_scenario("mixed", [("Host", "private", [], None), ("Ann", "direct", [], None)])


def s_mesh4():
    return mesh_scenario("mesh4", [("Host", "private", [], None), ("Bo", "direct", [], None),
                                   ("Cy", "private", [], None), ("Di", "direct", [], None)], seconds=10)


def s_mesh8():
    specs = [(f"P{i}", "private" if i % 2 == 0 else "direct", [], None) for i in range(8)]
    return mesh_scenario("mesh8", specs, seconds=15)


def s_redial():
    folder = OUT / "redial"
    specs = [("Host", "private", [], None), ("Ann", "private", ["--redial-after", "4"], None)]
    players, codes, reports, relay = game(folder, specs, seconds=12)
    problems = [f"{r.get('name')} exit {c}" for r, c in zip(reports, codes) if c != 0]
    gens = {(r["name"], p["name"]): p["gen"] for r in reports for p in r.get("peers", [])}
    if any(g != 1 for g in gens.values()):
        problems.append(f"generations after the re-dial: {gens}")
    loss = max((p["lossPercent"] for r in reports for p in r.get("peers", [])), default=100)
    return {"pass": not problems, "problems": problems, "generations": {f"{a}->{b}": g for (a, b), g in gens.items()},
            "maxLossPercent": loss, "relay": relay}


def bandwidth(name, specs, seconds=30, rate=20, trace=None):
    result = mesh_scenario(name, specs, seconds=seconds, rate=rate)
    relay, run, n = result["relay"], result["seconds"], len(specs)
    private = sum(1 for _, privacy, _, _ in specs if privacy == "private")
    if run > 0 and private:
        result["perPrivatePlayer"] = {
            "relayToPlayerBytesPerSecond": round(relay["toClientBytes"] / run / private),
            "playerToRelayBytesPerSecond": round(relay["toServerBytes"] / run / private),
            "relayToPlayerPacketsPerSecond": round(relay["toClientPackets"] / run / private, 1),
            "relayToPlayerMBPerMinute": round(relay["toClientBytes"] / run / private * 60 / 1e6, 2),
            "relayToPlayerGBPerHour": round(relay["toClientBytes"] / run / private * 3600 / 1e9, 4),
        }
    if trace:
        ev = [tuple(map(float, l.split())) for l in pathlib.Path(trace).read_text().splitlines()]
        span = ev[-1][0] - ev[0][0]
        result["gameOwnUdpBytesPerSecondPerPeer"] = round(sum(s + 28 for _, s in ev) / span)
    return result


TRACES = ROOT / "out" / "poc" / "traces"


def traced(i):
    return ["--trace", str(TRACES / ("match20-host.txt" if i == 0 else "match20-join.txt"))]


def s_bandwidth_trace2():
    return bandwidth("bandwidth-trace2", [(f"P{i}", "private", traced(i), None) for i in range(2)],
                     trace=TRACES / "match20-host.txt")


def s_bandwidth_trace8():
    return bandwidth("bandwidth-trace8", [(f"P{i}", "private", traced(i), None) for i in range(8)],
                     trace=TRACES / "match20-host.txt")


def s_bandwidth2():
    return bandwidth("bandwidth2", [("Host", "private", [], None), ("Ann", "private", [], None)])


def s_bandwidth8():
    return bandwidth("bandwidth8", [(f"P{i}", "private", RTC_LOG, None) for i in range(8)])


# POC_RTC_LOG=info (or debug) adds libdatachannel's own log to the 8-player runs, to diagnose a failure
RTC_LOG = ["--rtc-log", os.environ["POC_RTC_LOG"]] if os.environ.get("POC_RTC_LOG") else []


def probe(name, victim_hosts, victim_exe, victim_extra, seconds=12):
    """A modified client against a Private victim. Returns the probe's report and the victim's."""
    folder = OUT / name
    folder.mkdir(parents=True, exist_ok=True)
    vp = ports(0)
    probe_args = [str(PATCHED / "online_probe.exe"), "--server", SERVER, "--seconds", str(seconds),
                  "--victim-ports", f"{vp[0]}-{vp[1]}", "--relay-ports", f"{RELAY_PORTS[0]}-{RELAY_PORTS[1]}"]
    victim = Player(folder, "Victim", "private", 0, victim_exe, victim_extra)
    probe_out, probe_err = folder / "Probe.out", folder / "Probe.err"
    for attempt in range(6):
        if victim_hosts:
            victim.extra += ["--give-up", str(seconds)]
            victim.start(SERVER, None, 1, 2, linger=0)
            room = victim.room()
            if not room:
                victim.finish(10)
                time.sleep(16)
                continue
            proc = subprocess.Popen(probe_args + ["--join", room], stdout=probe_out.open("w"), stderr=probe_err.open("w"))
        else:
            proc = subprocess.Popen(probe_args + ["--host"], stdout=probe_out.open("w"), stderr=probe_err.open("w"))
            end = time.time() + 10
            room = None
            while time.time() < end and not room:
                room = last_line(probe_out, "ROOM ") if probe_out.exists() else None
                time.sleep(0.1)
            if not room:
                proc.wait(30)
                time.sleep(16)
                continue
            victim.extra += ["--give-up", str(seconds - 2)]
            victim.start(SERVER, room, 1, 2, linger=0)
        break
    else:
        raise RuntimeError("hosting stayed limited")
    proc.wait(seconds + 60)
    code, victim_report = victim.finish(seconds + 60)
    probe_report = json.loads(last_line(probe_out, "REPORT ") or "{}")
    return probe_report, code, victim_report


def leak_result(probe_report, code, victim_report, want_leak):
    leaks = probe_report.get("leaks", [])
    heard = probe_report.get("heard", {})
    victim_classes = sorted({k.split()[0] for sources in heard.values() for k in sources})
    ok = bool(leaks) == want_leak
    return {"pass": ok, "leaks": len(leaks), "leakSample": leaks[:3], "heardFrom": victim_classes,
            "heard": heard, "victimExit": code, "victimFailure": victim_report.get("failure", "")}


def s_probe_victim_joins():
    return leak_result(*probe("probe-victim-joins", False, PATCHED / "online_peer.exe", []), want_leak=False)


def s_probe_victim_hosts():
    return leak_result(*probe("probe-victim-hosts", True, PATCHED / "online_peer.exe", []), want_leak=False)


def s_control_stock():
    """Negative control: the same victim on libjuice without the relay policy must be caught."""
    return leak_result(*probe("control-stock", False, STOCK / "online_peer.exe", ["--unsafe-stock"]), want_leak=True)


def looked_up(name):
    """Whether the victim asked the system resolver for the probe's name (libdatachannel's verbose log)."""
    text = (OUT / name / "Victim.err").read_text(encoding="utf-8", errors="replace")
    return [l.strip() for l in text.splitlines() if "mode=lookup" in l and "localhost" in l][:2]


def s_control_names():
    """Negative control: with the name filter off, the victim looks up the probe's name candidate."""
    probe_report, code, victim_report = probe("control-names", False, PATCHED / "online_peer.exe",
                                              ["--unsafe-names", "--rtc-log", "verbose"])
    result = leak_result(probe_report, code, victim_report, want_leak=False)
    result["lookups"] = looked_up("control-names")
    result["pass"] = result["pass"] and bool(result["lookups"])
    return result


def s_names_filtered():
    probe_report, code, victim_report = probe("names-filtered", False, PATCHED / "online_peer.exe", ["--rtc-log", "verbose"])
    result = leak_result(probe_report, code, victim_report, want_leak=False)
    result["lookups"] = looked_up("names-filtered")
    result["nameCandidateUsed"] = bool(probe_report.get("heard", {}).get("name", {}))
    result["pass"] = result["pass"] and not result["lookups"] and not result["nameCandidateUsed"]
    return result


def s_no_relay():
    """A Private player on a server with no relay stays unconnected; nothing falls back to Direct."""
    folder = OUT / "no-relay"
    try:
        players, codes, reports, relay = game(folder, [("Host", "direct", [], None), ("Ann", "private", [], None)],
                                              seconds=3, server=NO_RELAY_SERVER)
    except Exception as e:  # no second Worker running
        return {"pass": None, "skipped": str(e)}
    ann = reports[1]
    connected = [p for p in ann.get("peers", []) if p.get("open")]
    ok = codes[1] == 4 and not connected and ann.get("failure", "").startswith("relay:")
    return {"pass": ok, "annExit": codes[1], "annFailure": ann.get("failure"), "annConnections": len(connected)}


SCENARIOS = {f.__name__[2:].replace("_", "-"): f for f in [
    s_direct, s_private, s_mixed, s_mesh4, s_redial, s_probe_victim_joins, s_probe_victim_hosts,
    s_names_filtered, s_control_stock, s_control_names, s_no_relay, s_mesh8, s_bandwidth2, s_bandwidth8,
    s_bandwidth_trace2, s_bandwidth_trace8]}


def main():
    wanted = sys.argv[1:] or list(SCENARIOS)
    OUT.mkdir(parents=True, exist_ok=True)
    results_path = OUT / "results.json"
    results = json.loads(results_path.read_text()) if results_path.exists() else {}
    for name in wanted:
        print(f"{name} ...", flush=True)
        started = time.time()
        try:
            results[name] = SCENARIOS[name]()
        except Exception as e:
            results[name] = {"pass": False, "error": repr(e)}
        results[name]["wallSeconds"] = round(time.time() - started, 1)
        status = {True: "PASS", False: "FAIL", None: "SKIP"}[results[name].get("pass")]
        print(f"  {status} {json.dumps({k: v for k, v in results[name].items() if k not in ('pairs', 'heard')})[:600]}", flush=True)
        results_path.write_text(json.dumps(results, indent=2))
    failed = [n for n in wanted if results[n].get("pass") is False]
    print("failed: " + (", ".join(failed) if failed else "none"))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
