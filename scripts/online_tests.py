# mechassault-recomp (developers' tests only, 2026-12-15): Online Play and LAN tests that drive real game copies on
# this PC through the game's own menus (scripts/online_harness.py). Needs the local signalling server
# (online/signal: npx wrangler dev --local --port 8789 --var ADDRESS_SECRET:local --var STUN:none
#  --var LOCAL_TEST_LOOPBACK:allow) and a test folder whose settings.toml has lobby_url = 'ws://127.0.0.1:8789'.
#
#   python scripts/online_tests.py <test folder> <out folder> <test> [options]
# tests: smoke (host, join by code, both in Staging), match (smoke, then a match), cycles (host/join/leave N times),
# codes (wrong, unknown, closed codes and pastes), lan (LAN host and join)
import argparse
import json
import os
import random
import sys
import time
import traceback

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from online_harness import Copy, Timeout  # noqa: E402

ALPHABET = "23456789ABCDEFGHJKMNPQRSTVWXYZ"
MULTIPLAYER = "Player 'Mech Selection Menu"
PROFILE = "GoGui Form@00313B18"
ONLINE = "Xbox Live Lobby"
KEYBOARD = "Virtual Keyboard"
NEW_GAME = "GoGui Form@00313A18"
STAGING = "GoGui Form@00315298"


class Run:
    def __init__(self, out):
        self.out = out
        os.makedirs(out, exist_ok=True)
        self.events = []
        self.t0 = time.time()
        self.logf = open(os.path.join(out, "run.log"), "a", encoding="utf-8")

    def say(self, *a):
        line = f"[{time.time() - self.t0:8.1f}] " + " ".join(str(x) for x in a)
        print(line, flush=True)
        self.logf.write(line + "\n")
        self.logf.flush()

    def event(self, kind, **kw):
        kw.update(kind=kind, t=round(time.time() - self.t0, 1))
        self.events.append(kw)
        with open(os.path.join(self.out, "events.jsonl"), "a", encoding="utf-8") as f:
            f.write(json.dumps(kw) + "\n")

    def shot(self, c, tag):
        path = os.path.join(self.out, f"{tag}.png")
        c.shot(path)
        return path


def to_main_menu(c, run):
    c.wait(r"menulog: screen 'Main Menu", 120)
    time.sleep(1.0)
    c.press("start", after=1.5)
    c.read()
    if "Profile Select" in c.screen:  # Start on the title also chose Campaign
        c.mark()
        c.press("b")
        c.wait_screen("Main Menu", 15)
    time.sleep(0.5)


def to_multiplayer(c, run):
    to_main_menu(c, run)
    c.mark()
    c.press("down")
    c.press("a")
    c.wait_screen(MULTIPLAYER, 15)
    time.sleep(0.6)


def through_profile(c, run, until, timeout=20):
    """Player 1 picks the profile and goes on: presses A until the screen `until` is up."""
    end = time.time() + timeout
    while time.time() < end:
        c.read()
        if c.screen.split("@")[0] == until or c.screen.endswith("@" + until) or c.screen == until:
            return
        c.press("a", after=0.9)
    raise Timeout(f"{c.name}: never reached {until} (screen {c.screen})")


def to_online(c, run):
    to_multiplayer(c, run)
    c.press("down")
    c.press("down")
    c.mark()
    c.press("a")
    c.wait_screen(PROFILE, 15)
    through_profile(c, run, ONLINE)
    time.sleep(0.6)


def to_lan(c, run):
    to_multiplayer(c, run)
    c.press("down")
    c.mark()
    c.press("a")
    c.wait_screen(PROFILE, 15)
    # the profile screen leads to the games list; A on it would join a listed game, so stop at the list
    end = time.time() + 20
    while time.time() < end:
        c.read()
        if c.screen != PROFILE and c.screen.startswith("GoGui Form"):
            return
        c.press("a", after=0.9)
    raise Timeout(f"{c.name}: never left the profile screen")


def host_game(c, run, timeout=60):
    """From Online Play's screen: Host Game, the New Game screen with its defaults, Staging; the code."""
    c.mark()
    c.press("a")  # HOST GAME (the IP warning is accepted in the test settings)
    c.wait_screen(NEW_GAME, 15)
    time.sleep(0.5)
    c.press("a")  # the defaults: on to Staging
    c.wait_screen(STAGING, 15)
    m = c.wait(r"the game's code is ([A-Z0-9]+)", timeout)
    return m.group(1)


def join_code(c, run, code, enter=True, paste=False):
    """From Online Play's screen: Join Game, the code typed (or pasted) and Enter."""
    c.mark()
    c.press("down")
    c.press("a")
    c.wait_screen(KEYBOARD, 15)
    time.sleep(0.4)
    if paste:
        set_clipboard(code)
        c.char(22)
        time.sleep(0.4)
    elif code:
        for _ in range(8):  # whatever the keyboard kept, gone
            c.char(8)
            time.sleep(0.05)
        c.type(code)
    time.sleep(0.4)
    if enter:
        c.mark()
        c.char(13)


def set_clipboard(text):
    import subprocess
    subprocess.run(["powershell", "-NoProfile", "-Command", f"Set-Clipboard -Value '{text}'"], check=False)


def wait_joined(c, timeout=60):
    """The joiner is in the host's Staging: its game took it in (its connection to the host is open)."""
    k, m = c.wait_any([r"online: In a game: [1-9] other player", r"online menu: the code found no game \((\d+)\)",
                       r"Unable to connect|has left the game"], timeout)
    return k == 0, m


def wait_host_sees(c, n, timeout=60):
    c.wait(rf"online: Hosting: {n} other player", timeout)


def back_out(c, presses=4):
    for _ in range(presses):
        c.press("b", after=0.8)


# ------------------------------------------------------------------ tests

def smoke(args, run):
    host = Copy(args.root, args.inst_a, "host")
    join = Copy(args.root, args.inst_b, "join")
    ok = False
    try:
        host.start()
        time.sleep(1.0)
        join.start()
        to_online(host, run)
        to_online(join, run)
        run.shot(host, "smoke_host_online")
        t = time.time()
        code = host_game(host, run)
        run.say("host code", code, f"{time.time() - t:.1f} s")
        run.shot(host, "smoke_host_staging")
        t = time.time()
        join_code(join, run, code)
        joined, m = wait_joined(join)
        run.say("joined" if joined else f"not joined: {m.group(0)}", f"{time.time() - t:.1f} s")
        if joined:
            wait_host_sees(host, 1, 30)
            time.sleep(2)
            run.shot(host, "smoke_host_with_player")
            run.shot(join, "smoke_join_staging")
            ok = True
        run.event("smoke", ok=ok, connect_s=round(time.time() - t, 1))
    except Exception as e:
        run.say("FAILED:", e)
        traceback.print_exc()
        run.shot(host, "smoke_fail_host")
        run.shot(join, "smoke_fail_join")
        run.event("smoke", ok=False, error=str(e))
    finally:
        host.stop()
        join.stop()
    return ok


def start_match(host, join, run, timeout=120):
    """Both in Staging: the joiner is Ready (X), the host Launches (A); both in play."""
    join.press("x")
    time.sleep(1.5)
    host.mark()
    join.mark()
    host.press("a")
    t = time.time()
    end = t + timeout
    in_host = in_join = False
    pressed = 1
    while time.time() < end and not (in_host and in_join):
        host.read()
        join.read()
        in_host = in_host or any("menulog: in play" in l for l in host.lines[host.cursor:])
        in_join = in_join or any("menulog: in play" in l for l in join.lines[join.cursor:])
        if not in_host and time.time() - t > 8 * pressed and pressed < 3 and host.screen.endswith("00315298"):
            host.press("a")  # a box asked to confirm, or the first press came too soon
            pressed += 1
        time.sleep(0.3)
    if not (in_host and in_join):
        raise Timeout(f"match did not start (host {in_host}, joiner {in_join})")
    return time.time() - t


def play_a_little(c, seconds=20):
    """Walk forward, turn and fire for a while (the joiner's and host's own 'Mechs)."""
    end = time.time() + seconds
    while time.time() < end:
        c.hold("ly", 2500, 30000)
        c.hold("rt", 800)
        time.sleep(1.2)
        c.hold("rx", 600, random.choice([-25000, 25000]))
        time.sleep(1.4)


def quit_match(c):
    """The pause menu's Quit Mission (3 down), and yes to its question."""
    c.press("start", after=1.2)
    for _ in range(3):
        c.press("down", after=0.4)
    c.press("a", after=1.0)
    c.press("a", after=1.0)


def match(args, run):
    host = Copy(args.root, args.inst_a, "host")
    join = Copy(args.root, args.inst_b, "join")
    ok = False
    try:
        host.start()
        time.sleep(1.0)
        join.start()
        to_online(host, run)
        to_online(join, run)
        code = host_game(host, run)
        join_code(join, run, code)
        joined, m = wait_joined(join)
        if not joined:
            raise Timeout(f"not joined: {m.group(0)}")
        wait_host_sees(host, 1, 30)
        time.sleep(2)
        s = start_match(host, join, run)
        run.say(f"match started in {s:.1f} s")
        time.sleep(6)
        run.shot(host, "match_host_play")
        run.shot(join, "match_join_play")
        play_a_little(host, args.play)
        run.shot(host, "match_host_play2")
        run.shot(join, "match_join_play2")
        quit_match(host)
        host.mark()
        join.mark()
        for i in range(args.watch):
            time.sleep(5)
            host.read()
            join.read()
            run.say(f"after quit {5 * (i + 1)} s: host {host.screen} / joiner {join.screen}")
            run.shot(host, f"after_host_{i:02d}")
            run.shot(join, f"after_join_{i:02d}")
        ok = True
        run.event("match", ok=True, start_s=round(s, 1))
    except Exception as e:
        run.say("FAILED:", e)
        traceback.print_exc()
        run.shot(host, "match_fail_host")
        run.shot(join, "match_fail_join")
        run.event("match", ok=False, error=str(e))
    finally:
        if not args.keep:
            host.stop()
            join.stop()
    return ok


def cycles(args, run):
    """Host, join, a match, the host quits, both back on Online Play's screen; again with the same code."""
    host = Copy(args.root, args.inst_a, "host")
    join = Copy(args.root, args.inst_b, "join")
    passed = 0
    try:
        host.start()
        time.sleep(1.0)
        join.start()
        to_online(host, run)
        to_online(join, run)
        first = None
        for i in range(args.count):
            t = time.time()
            try:
                code = host_game(host, run)
                same = first is None or code == first
                first = first or code
                join_code(join, run, None if i else code)  # later rounds: the code the keyboard kept
                joined, m = wait_joined(join)
                if not joined:
                    raise Timeout(f"not joined: {m.group(0)}")
                wait_host_sees(host, 1, 30)
                connect_s = time.time() - t
                time.sleep(1.5)
                s = start_match(host, join, run)
                play_a_little(host, args.play)
                if i == 0 or i == args.count - 1:
                    run.shot(host, f"cycle{i:03d}_host_play")
                    run.shot(join, f"cycle{i:03d}_join_play")
                host.mark()
                join.mark()
                quit_match(host)
                join.wait(r"online: left the game", 30)
                time.sleep(1.5)
                join.press("a", after=1.0)  # Continue on "The host Xbox has left the game."
                host.wait(r"menulog: screen 'Xbox Live Lobby", 60)
                join.wait(r"menulog: screen 'Xbox Live Lobby", 60)
                time.sleep(1.0)
                if i == 0:
                    run.shot(host, "cycle_back_host")
                    run.shot(join, "cycle_back_join")
                passed += 1
                run.say(f"cycle {i + 1}: ok, code {'same' if same else 'NEW'}, joined in {connect_s:.1f} s, "
                        f"match started in {s:.1f} s, round {time.time() - t:.0f} s; host {host.stats()} join {join.stats()}")
                run.event("cycle", n=i + 1, ok=True, same_code=same, connect_s=round(connect_s, 1),
                          start_s=round(s, 1), host=host.stats(), join=join.stats())
            except Exception as e:
                run.say(f"cycle {i + 1}: FAILED: {e}")
                run.shot(host, f"cycle{i:03d}_fail_host")
                run.shot(join, f"cycle{i:03d}_fail_join")
                run.event("cycle", n=i + 1, ok=False, error=str(e))
                break
    finally:
        host.stop()
        join.stop()
    run.say(f"{passed} of {args.count} cycles passed")
    return passed == args.count


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("root")
    ap.add_argument("out")
    ap.add_argument("test")
    ap.add_argument("--inst-a", type=int, default=3)
    ap.add_argument("--inst-b", type=int, default=4)
    ap.add_argument("--count", type=int, default=1)
    ap.add_argument("--play", type=int, default=20)
    ap.add_argument("--watch", type=int, default=0)
    ap.add_argument("--keep", action="store_true")
    args = ap.parse_args()
    run = Run(args.out)
    ok = globals()[args.test](args, run)
    sys.exit(0 if ok else 1)


if __name__ == "__main__":
    main()
