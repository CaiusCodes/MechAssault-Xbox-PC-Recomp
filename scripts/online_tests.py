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
import re
import sys
import time
import traceback

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from online_harness import Copy, Timeout, user32  # noqa: E402
import ctypes
import ctypes.wintypes as wt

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
    time.sleep(2.5)  # the title takes no press in its first moments
    for _ in range(6):  # Start until the title leaves (a press in its first moments can be lost)
        c.press("start", hold=200, after=1.5)
        c.read()
        if not c.screen.startswith("Main Menu"):
            break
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
    # the profile screen (skipped once a profile was used: src/game/lan_menu.cpp), then the games list
    k, _ = c.wait_any([r"menulog: screen '.*' vt 00313B18", r"straight to the games list"], 15)
    if k == 1:
        c.wait(r"xnet: bind .*:21001", 15)
        time.sleep(0.5)
        c.read()
        return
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


_clip_saved = None


def set_clipboard(text):
    """The clipboard set for a paste test; what was on it before is put back when the test ends (main)."""
    import subprocess
    global _clip_saved
    if _clip_saved is None:
        r = subprocess.run(["powershell", "-NoProfile", "-Command", "Get-Clipboard -Raw"], capture_output=True, text=True)
        _clip_saved = r.stdout if r.returncode == 0 else ""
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
    host.press("start")  # Start Game since v0.8.10 (A before)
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
            host.press("start")  # a box asked to confirm, or the first press came too soon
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
                join_code(join, run, None if (i and first == code) else code)  # later rounds: the kept code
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
                if not args.keep_going:
                    break
                # the watchdog: both copies closed and started again, then on to the next round
                host.stop()
                join.stop()
                time.sleep(2)
                host.start()
                time.sleep(1.0)
                join.start()
                to_online(host, run)
                to_online(join, run)
                first = None
    finally:
        host.stop()
        join.stop()
    run.say(f"{passed} of {args.count} cycles passed")
    return passed == args.count


def keyboard_again(c, timeout=30):
    c.wait_screen(KEYBOARD, timeout)


def box_then_ok(c, run, tag, timeout=40):
    """One of Online Play's message boxes comes up: a screenshot, then A (OK)."""
    c.wait(r"menulog: box up", timeout)
    time.sleep(0.8)
    run.shot(c, tag)
    t = time.time()
    c.press("a", after=0.6)
    c.wait(r"menulog: box answered", 10)
    return t


def clear_keyboard(c):
    for _ in range(8):
        c.char(8)
        time.sleep(0.04)


def codes(args, run):
    """Code entry: wrong length, unknown, closed, a paste, Enter pressed many times, cancel while connecting."""
    host = Copy(args.root, args.inst_a, "host")
    join = Copy(args.root, args.inst_b, "join")
    results = {}

    def check(name, fn):
        t = time.time()
        try:
            fn()
            results[name] = "pass"
            run.say(f"{name}: pass ({time.time() - t:.1f} s)")
            run.event("code-case", name=name, ok=True, s=round(time.time() - t, 1))
        except Exception as e:
            results[name] = f"FAIL: {e}"
            run.say(f"{name}: FAIL: {e}")
            run.shot(join, f"codes_fail_{name}")
            run.event("code-case", name=name, ok=False, error=str(e))
            # back to a known place: Online Play's screen, then its keyboard
            for _ in range(3):
                join.read()
                if join.screen.startswith(KEYBOARD):
                    return
                join.press("b", after=1.0)

    try:
        join.start()
        to_online(join, run)
        join.mark()
        join.press("down")
        join.press("a")
        keyboard_again(join)
        time.sleep(0.5)
        run.shot(join, "codes_keyboard_empty")

        def short():
            join.mark()
            join.type("ABC")
            run.shot(join, "codes_short_typed")
            join.char(13)
            box_then_ok(join, run, "codes_short_box")
            keyboard_again(join)
            clear_keyboard(join)
        check("too_short", short)

        def unknown():
            join.mark()
            code = "".join(random.choice(ALPHABET) for _ in range(7))
            join.type(code)
            join.char(13)
            box_then_ok(join, run, "codes_unknown_box")
            keyboard_again(join)
            time.sleep(0.6)
            run.shot(join, "codes_unknown_back")
            clear_keyboard(join)
        check("unknown", unknown)

        def lower_and_junk():
            # typed in lower case with keys a code never has: only the code's characters go in, in upper case
            join.mark()
            join.type("k7-q 2xm")
            time.sleep(0.5)
            run.shot(join, "codes_lower_typed")
            clear_keyboard(join)
        check("lower_case_typing", lower_and_junk)

        def paste():
            join.mark()
            set_clipboard("Pass code: abc-2345  (see you there)")
            join.char(22)
            time.sleep(0.6)
            join.read()
            if not any("a paste (" in l and "gave 7" in l for l in join.lines[join.cursor:]):
                raise Timeout("the paste gave no whole code")
            run.shot(join, "codes_pasted")
            clear_keyboard(join)
        check("paste", paste)

        def enter_spam():
            join.mark()
            code = "".join(random.choice(ALPHABET) for _ in range(7))
            join.type(code)
            for _ in range(6):
                join.char(13)
                time.sleep(0.03)
            box_then_ok(join, run, "codes_spam_box")
            keyboard_again(join)
            time.sleep(2.0)
            join.read()
            ups = sum(1 for l in join.lines[join.cursor:] if "menulog: box up" in l)
            if ups:
                raise Timeout(f"{ups} more boxes after one code")
            clear_keyboard(join)
        check("enter_many_times", enter_spam)

        host.start()
        to_online(host, run)

        def closed():
            code = host_game(host, run)
            host.mark()
            host.press("b", after=1.0)  # Staging -> New Game: the room closes
            host.wait(r"online: stopped hosting", 20)
            host.wait_screen(NEW_GAME, 10)
            host.press("b", after=1.0)  # New Game -> Online Play's screen
            host.wait_screen(ONLINE, 15)
            run.shot(host, "codes_host_after_cancel")
            join.mark()
            join.type(code)
            join.char(13)
            box_then_ok(join, run, "codes_closed_box")
            keyboard_again(join)
            clear_keyboard(join)
            # the host hosts again: the same code, and the joiner gets in with it
            time.sleep(0.8)
            code2 = host_game(host, run)
            if code2 != code:
                raise Timeout(f"host got a new code {code2} for {code}")
            join.mark()
            join.type(code)
            join.char(13)
            joined, m = wait_joined(join)
            if not joined:
                raise Timeout(f"not joined after the host came back: {m.group(0)}")
            run.shot(join, "codes_joined_after_reopen")
        check("closed_then_reopened", closed)

        def cancel_connecting():
            # the joiner leaves Staging (B), back on Online Play's screen, joins again with the kept code
            join.mark()
            join.press("b", after=1.5)
            join.wait_screen(ONLINE, 20)
            time.sleep(1.0)
            run.shot(join, "codes_back_on_online_play")
            join.read()
            focus = [l for l in join.lines[join.cursor:] if "menulog: focus" in l]
            run.say(f"focus on return: {focus[-1] if focus else '?'}")
            if focus and "Optimatch" in focus[-1]:
                join.press("a")
            else:
                join.press("down")
                join.press("a")
            keyboard_again(join)
            time.sleep(0.5)
            run.shot(join, "codes_keyboard_kept_code")
            join.mark()
            join.char(13)  # the kept code
            joined, m = wait_joined(join)
            if not joined:
                raise Timeout(f"not joined again: {m.group(0)}")
        check("leave_and_rejoin", cancel_connecting)
    finally:
        host.stop()
        join.stop()
    run.say(json.dumps(results, indent=1))
    return all(v == "pass" for v in results.values())


def full(args, run):
    """A room with 2 seats (XBE_ONLINE_SEATS=2): the second player to join is told the game is full."""
    host = Copy(args.root, args.inst_a, "host", env={"XBE_ONLINE_SEATS": "2"})
    join = Copy(args.root, args.inst_b, "join")
    third = Copy(args.root, args.inst_c, "third")
    ok = False
    try:
        for c in (host, join, third):
            c.start()
        for c in (host, join, third):
            to_online(c, run)
        code = host_game(host, run)
        join_code(join, run, code)
        joined, m = wait_joined(join)
        if not joined:
            raise Timeout(f"the first player did not get in: {m.group(0)}")
        join_code(third, run, code)
        box_then_ok(third, run, "full_box")
        keyboard_again(third)
        run.say("the third player was told the game is full, and is back on the keyboard")
        # a seat frees up: the first player leaves, the third gets in with the same code
        join.mark()
        join.press("b", after=1.5)
        join.wait_screen(ONLINE, 20)
        host.wait(r"member m\d+ left", 20)
        time.sleep(1.0)
        third.mark()
        third.char(13)
        joined, m = wait_joined(third)
        if not joined:
            raise Timeout(f"the third player did not get in once a seat was free: {m.group(0)}")
        run.shot(third, "full_third_in")
        run.shot(join, "full_join_back_on_online_play")
        ok = True
    finally:
        for c in (host, join, third):
            c.stop()
    return ok


def down(args, run):
    """The server stopped: Host Game and Join Game say so, and nothing hangs."""
    host = Copy(args.root, args.inst_a, "host")
    join = Copy(args.root, args.inst_b, "join")
    ok = True
    try:
        host.start()
        join.start()
        to_online(host, run)
        to_online(join, run)
        run.shot(host, "down_online_play")
        host.mark()
        host.press("a")
        time.sleep(6)
        host.read()
        run.say("host: " + " | ".join(l.strip() for l in host.lines[host.cursor:] if "online" in l or "menulog: box" in l)[:1500])
        run.shot(host, "down_host")
        if host.screen.endswith(NEW_GAME):
            host.press("a")
            time.sleep(8)
            run.shot(host, "down_host_staging")
            host.mark()
            host.press("b", after=1.5)
            host.press("b", after=1.5)
            host.wait_screen(ONLINE, 15)
            run.say("host: back on Online Play's screen")
        join_code(join, run, "HBCD234")
        try:
            box_then_ok(join, run, "down_join_box", timeout=40)
            keyboard_again(join)
        except Timeout as e:
            ok = False
            run.say(f"join: {e}")
            run.shot(join, "down_join_stuck")
    finally:
        host.stop()
        join.stop()
    return ok


def lan(args, run):
    """System Link (LAN / VIRTUAL LAN) still works on its own: a host makes a game with Y, the other copy sees it
    listed and joins with A, a match starts and ends; no pass code, nothing asked of the Online Play server."""
    host = Copy(args.root, args.inst_a, "host", exe=args.exe)
    join = Copy(args.root, args.inst_b, "join", exe=args.exe)
    ok = False
    try:
        host.start()
        time.sleep(1.0)
        join.start()
        to_lan(host, run)
        to_lan(join, run)
        time.sleep(1.0)
        run.shot(host, "lan_list_empty")
        host.mark()
        host.press("y")
        host.wait_screen(NEW_GAME, 15)
        time.sleep(0.5)
        host.press("a")
        host.wait_screen(STAGING, 15)
        t = time.time()
        # the joiner's list shows the game: A joins it
        end = time.time() + 40
        while time.time() < end:
            join.read()
            if join.screen.endswith(STAGING):
                break
            join.press("a", after=1.5)
        join.wait_screen(STAGING, 5)
        run.say(f"LAN: the joiner is in the host's Staging {time.time() - t:.1f} s after the game was made")
        time.sleep(1.5)
        run.shot(host, "lan_host_staging")
        run.shot(join, "lan_join_staging")
        start_match(host, join, run)
        run.say("LAN: in play")
        play_a_little(host, 6)
        run.shot(host, "lan_in_play")
        host.mark()
        join.mark()
        quit_match(host)
        host.wait(r"Relaunched|handover: the previous instance", 90)
        time.sleep(2)
        run.shot(join, "lan_join_host_left")
        join.press("a", after=1.0)  # the game's own "the host left" box
        join.wait(r"Relaunched|handover: the previous instance", 60)
        time.sleep(6)
        host.read()
        join.read()
        run.say(f"LAN after the match: host on {host.screen}, joiner on {join.screen}")
        time.sleep(3)
        run.shot(host, "lan_host_after_match")
        run.shot(join, "lan_join_after_match")
        bad = []
        for c in (host, join):
            c.read()
            for l in c.lines:
                if re.search(r"game's code|asking for your game's code|Online Play server|restarted out of Online Play", l):
                    bad.append(f"{c.name}: {l.strip()}")
        if bad:
            run.say("LAN touched Online Play: " + " | ".join(bad[:6]))
        else:
            run.say("LAN: no pass code, no Online Play server, no Online Play screen after the match")
        ok = not bad
    finally:
        host.stop()
        join.stop()
    return ok


def sizes(args, run):
    """Online Play's screens at each window size: the screen, the code keyboard with a code, a message box,
    the host's Staging with its code. One copy at a time; settings.toml's size is put back afterwards."""
    path = os.path.join(args.root, "settings.toml")
    with open(path, encoding="utf-8") as f:
        saved = f.read()
    import re as _re
    ok = True
    try:
        for size in args.sizes.split(","):
            w, h = size.split("x")
            text = _re.sub(r"(?m)^width = .*$", f"width = {w}", saved)
            text = _re.sub(r"(?m)^height = .*$", f"height = {h}", text)
            with open(path, "w", encoding="utf-8") as f:
                f.write(text)
            c = Copy(args.root, args.inst_a, "host", exe=args.exe)
            try:
                c.start()
                to_online(c, run)
                time.sleep(0.8)
                hwnd, _ = c.window()
                cr = wt.RECT()
                user32.GetClientRect(hwnd, ctypes.byref(cr))
                run.say(f"{size}: the window's client area is {cr.right}x{cr.bottom}")
                run.shot(c, f"{size}_1_online_play")
                c.mark()
                c.press("down")
                c.press("a")
                c.wait_screen(KEYBOARD, 15)
                time.sleep(0.4)
                c.type("Q7RM2XK")
                time.sleep(0.6)
                run.shot(c, f"{size}_2_keyboard")
                c.char(13)
                box_then_ok(c, run, f"{size}_3_no_game_box")
                keyboard_again(c)
                c.press("b", after=1.0)
                c.wait_screen(ONLINE, 15)
                time.sleep(0.6)
                c.press("up")
                host_game(c, run)
                time.sleep(1.5)
                run.shot(c, f"{size}_4_host_staging")
            except Exception as e:
                ok = False
                run.say(f"{size}: FAIL {e}")
                run.shot(c, f"{size}_fail")
            finally:
                c.stop()
    finally:
        with open(path, "w", encoding="utf-8") as f:
            f.write(saved)
    return ok


KEY_ROWS = ["1234567890", "abcdefghij", "klmnopqrst", "uvwxyz"]


def key_pos(name):
    if name == "Done":
        return 0, -1
    if name.lower().startswith("backspace"):
        return 3, 7
    for r, row in enumerate(KEY_ROWS):
        if len(name) == 1 and name.lower() in row:
            return r, row.index(name.lower())
    return None


def focus_now(c):
    c.read()
    for l in reversed(c.lines):
        m = re.search(r"menulog: focus '([^']*)'", l)
        if m:
            return m.group(1)
    return "?"


def pad_type(c, run, code, limit=14):
    """The code entered with the pad alone: the cursor walked to each key, A on it; then the cursor at Done."""
    presses = 0
    for ch in code:
        target = ch if len(ch) > 1 else ch.lower()
        while True:
            cur = focus_now(c)
            if cur.lower() == target.lower():
                break
            p = key_pos(cur)
            t = key_pos(target)
            if p is None or t is None:
                raise Timeout(f"pad typing: unknown key {cur!r} or {target!r}")
            if p[0] != t[0]:
                c.press("down" if t[0] > p[0] else "up", hold=90, after=0.25)
            else:
                c.press("right" if t[1] > p[1] else "left", hold=90, after=0.25)
            presses += 1
            if presses > limit * len(code):
                raise Timeout(f"pad typing: never reached {target!r} (at {cur!r})")
        c.press("a", hold=90, after=0.3)
        presses += 1
    return presses


def pad_code(args, run):
    """A controller-only player: the code typed on the on-screen keyboard with the pad, then A on Done."""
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
        join.mark()
        join.press("down")
        join.press("a")
        join.wait_screen(KEYBOARD, 15)
        time.sleep(0.5)
        for _ in range(8):
            join.char(8)
        time.sleep(0.3)
        t = time.time()
        # a slip on the way: V typed, then Backspace (on the pad, its key) takes it back
        presses = pad_type(join, run, code[:3] + "v")
        presses += pad_type(join, run, ["Backspace"])
        time.sleep(0.4)
        typed = [l for l in join.lines if "online menu" in l]
        run.shot(join, "pad_code_after_backspace")
        presses += pad_type(join, run, code[3:])
        time.sleep(0.4)
        cur = focus_now(join)
        run.shot(join, "pad_code_typed")
        run.say(f"pad: {code} in {presses} presses, {time.time() - t:.1f} s; the cursor is now on {cur!r}")
        if cur != "Done":
            raise Timeout(f"the cursor did not go to Done after the 7th character (on {cur!r})")
        join.mark()
        join.press("a")
        joined, m = wait_joined(join)
        if not joined:
            raise Timeout(f"not joined: {m.group(0)}")
        time.sleep(1.5)
        run.shot(join, "pad_code_joined")
        ok = True
    finally:
        host.stop()
        join.stop()
    return ok


NETSIM_PROFILES = {
    # name: XBE_NETSIM for each copy (each impairs what it receives: one-way delay is half the round trip)
    "lan_0-5ms": "2,1,0,0,0",
    "rtt30": "15,3,0,0,0",
    "rtt80_loss0.5": "40,5,0.5,0,0",
    "rtt150_loss1": "75,8,1,0,0",
    "rtt250_loss2": "125,12,2,0,0",
    "rtt300_loss5": "150,15,5,0,0",
    "jitter_dup_reorder": "40,25,0.5,2,3",
}


def netpos_tracks(lines, t0):
    """XBE_NETPOS lines: {(id, remote): [(absolute time, x, z)]}; remote is the flag for another PC's object."""
    tracks = {}
    rx = re.compile(r"^\[\s*([\d.]+)\].*netpos (\d+) ([0-9A-F]+) (-?[\d.]+) (-?[\d.]+) (-?[\d.]+) ms (\d+)")
    for l in lines:
        m = rx.search(l)
        if m:
            remote = bool(int(m.group(3), 16) & 0x20000)
            tracks.setdefault((m.group(2), remote), []).append((t0 + float(m.group(1)), float(m.group(4)),
                                                                 float(m.group(6))))
    return tracks


def follow_stats(true_track, seen_track):
    """How the other copy saw a 'Mech: the delay that lines its path up best with where the 'Mech really was, how far
    off it still was at that delay (typical and worst), and its biggest one-frame jump (a snap)."""
    import bisect
    if len(true_track) < 20 or len(seen_track) < 20:
        return None
    tt = [p[0] for p in true_track]

    def at(t):
        k = bisect.bisect_left(tt, t)
        if k <= 0 or k >= len(tt):
            return None
        a, b = true_track[k - 1], true_track[k]
        f = (t - a[0]) / (b[0] - a[0]) if b[0] > a[0] else 0
        return a[1] + f * (b[1] - a[1]), a[2] + f * (b[2] - a[2])

    sample = seen_track[::3]
    best = None
    for lag_ms in range(-200, 1201, 10):
        errs = []
        for t, x, z in sample:
            p = at(t - lag_ms / 1000)
            if p:
                errs.append(((x - p[0]) ** 2 + (z - p[1]) ** 2) ** 0.5)
        if len(errs) > 20:
            mean = sum(errs) / len(errs)
            if best is None or mean < best[0]:
                best = (mean, lag_ms, sorted(errs))
    if not best:
        return None
    mean, lag, errs = best
    jumps = sorted(((b[1] - a[1]) ** 2 + (b[2] - a[2]) ** 2) ** 0.5 for a, b in zip(seen_track, seen_track[1:]))
    span = seen_track[-1][0] - seen_track[0][0]
    dist = sum(jumps)
    return {"lag_ms": lag, "off_mean": round(mean, 2), "off_p95": round(errs[int(0.95 * (len(errs) - 1))], 2),
            "off_max": round(errs[-1], 2), "jump_max": round(jumps[-1], 2),
            "jump_p99": round(jumps[int(0.99 * (len(jumps) - 1))], 3), "speed": round(dist / span, 1) if span else 0,
            "samples": len(seen_track)}


def view_stats(mover, mover_t0, viewer, viewer_t0):
    """The moving copy's own 'Mech (not remote, moved most) against the viewer's remote copy of it."""
    mt = netpos_tracks(mover, mover_t0)
    vt = netpos_tracks(viewer, viewer_t0)
    def moved(tr):
        return sum(((b[1] - a[1]) ** 2 + (b[2] - a[2]) ** 2) ** 0.5 for a, b in zip(tr, tr[1:]))
    own = [(moved(v), k) for k, v in mt.items() if not k[1]]
    if not own:
        return None
    _, key = max(own)
    seen = vt.get((key[0], True))
    if not seen:
        return {"error": f"the viewer has no remote object {key[0]}", "viewer_objects": [list(k) for k in vt]}
    return follow_stats(mt[key], seen)


def netsim(args, run):
    """Each network profile in turn: join by code, a match with the host's 'Mech walking, the other copy's view of
    it measured (XBE_NETPOS), the match ended. The profiles are simulated on this PC (XBE_NETSIM), not a real path."""
    names = args.profiles.split(",") if args.profiles else list(NETSIM_PROFILES)
    results = {}
    path = os.path.join(args.root, "settings.toml")
    with open(path, encoding="utf-8") as f:
        saved = f.read()
    try:
        if args.fps:
            with open(path, "w", encoding="utf-8") as f:
                f.write(re.sub(r"(?m)^fps_cap = .*$", f"fps_cap = {args.fps}", saved))
        for name in names:
            sim = NETSIM_PROFILES[name]
            host = Copy(args.root, args.inst_a, "host", env={"XBE_NETSIM": sim, "XBE_NETPOS": "1"})
            join = Copy(args.root, args.inst_b, "join", env={"XBE_NETSIM": sim, "XBE_NETPOS": "1"})
            r = {"netsim": sim, "fps_cap": args.fps or "settings"}
            try:
                host.start()
                time.sleep(1.0)
                join.start()
                to_online(host, run)
                to_online(join, run)
                code = host_game(host, run)
                t = time.time()
                join_code(join, run, code)
                joined, m = wait_joined(join, 90)
                r["join_s"] = round(time.time() - t, 1)
                if not joined:
                    raise Timeout(f"not joined: {m.group(0)}")
                wait_host_sees(host, 1, 30)
                time.sleep(1.5)
                t = time.time()
                start_match(host, join, run)
                r["start_s"] = round(time.time() - t, 1)
                time.sleep(3)
                join.mark()
                host.mark()
                play_a_little(host, args.play)
                join.read()
                host.read()
                gone = [l for l in join.lines[join.cursor:] + host.lines[host.cursor:]
                        if re.search(r"left the game|member m\d+ left|lost the connection|disconnected", l)]
                r["dropped"] = bool(gone)
                r["join_sees_host"] = view_stats(host.lines[host.cursor:], host.t0, join.lines[join.cursor:], join.t0)
                sim_lines = [l.strip() for l in join.lines if "(XBE_NETSIM)" in l][-1:]
                r["join_netsim"] = sim_lines[0] if sim_lines else ""
                run.shot(join, f"netsim_{name}_join_view")
                run.shot(host, f"netsim_{name}_host_view")
                quit_match(host)
                host.wait(r"menulog: screen 'Xbox Live Lobby'", 90)  # the restarted game back on Online Play's screen
                r["ok"] = not gone
            except Exception as e:
                r["ok"] = False
                r["error"] = str(e)
                run.shot(join, f"netsim_{name}_fail_join")
                run.shot(host, f"netsim_{name}_fail_host")
            finally:
                host.stop()
                join.stop()
                import shutil
                for c in (host, join):  # the copies' logs kept beside the results, without the position lines
                    try:
                        with open(c.logfile, "rb") as src, open(os.path.join(args.out, f"{name}_{c.name}.log"), "wb") as dst:
                            for line in src:
                                if b"netpos" not in line:
                                    dst.write(line)
                    except OSError:
                        pass
            results[name] = r
            run.say(f"{name}: {json.dumps(r)}")
            run.event("netsim", name=name, **{k: v for k, v in r.items() if k != "name"})
    finally:
        with open(path, "w", encoding="utf-8") as f:
            f.write(saved)
    with open(os.path.join(args.out, "netsim.json"), "w", encoding="utf-8") as f:
        json.dump(results, f, indent=1)
    return all(r.get("ok") for r in results.values())


def entries(args, run):
    """Code entry over and over in one session: the joiner types the host's code (or pastes it, every third time),
    is taken into Staging, leaves with B and is back on Online Play's screen; every fifth time a wrong code first,
    its message, and back to the keyboard. Memory and handles noted as it goes."""
    host = Copy(args.root, args.inst_a, "host")
    join = Copy(args.root, args.inst_b, "join")
    passed = 0
    times = []
    try:
        host.start()
        time.sleep(1.0)
        join.start()
        to_online(host, run)
        to_online(join, run)
        code = host_game(host, run)
        for i in range(args.count):
            t = time.time()
            try:
                join.mark()
                join.read()
                focus = focus_now(join)
                if focus != "Optimatch":
                    join.press("down")
                join.press("a")
                keyboard_again(join, 15)
                time.sleep(0.3)
                clear_keyboard(join)
                if i % 5 == 4:
                    wrong = "".join(random.choice(ALPHABET) for _ in range(7))
                    join.mark()
                    join.type(wrong)
                    join.char(13)
                    box_then_ok(join, run, f"entry{i:03d}_wrong", timeout=30) if i < 10 else box_then_ok_quiet(join)
                    keyboard_again(join, 15)
                    clear_keyboard(join)
                join.mark()
                if i % 3 == 2:
                    set_clipboard(f"code: {code.lower()[:3]}-{code.lower()[3:]}")
                    join.char(22)
                    time.sleep(0.3)
                else:
                    join.type(code)
                join.char(13)
                joined, m = wait_joined(join, 40)
                if not joined:
                    raise Timeout(f"not joined: {m.group(0)}")
                dt = time.time() - t
                times.append(dt)
                time.sleep(1.0)
                join.mark()
                join.press("b", after=1.0)
                join.wait_screen(ONLINE, 20)
                time.sleep(0.6)
                passed += 1
                if i % 10 == 9 or i == 0:
                    run.say(f"entry {i + 1}: ok in {dt:.1f} s; host {host.stats()} join {join.stats()}")
                run.event("entry", n=i + 1, ok=True, s=round(dt, 1), paste=i % 3 == 2, wrong_first=i % 5 == 4,
                          host=host.stats(), join=join.stats())
            except Exception as e:
                run.say(f"entry {i + 1}: FAILED: {e}")
                run.shot(join, f"entry{i:03d}_fail_join")
                run.shot(host, f"entry{i:03d}_fail_host")
                run.event("entry", n=i + 1, ok=False, error=str(e))
                for _ in range(3):  # back to Online Play's screen, if it can be reached
                    join.read()
                    if join.screen.endswith("00313BE8"):
                        break
                    join.press("b", after=1.2)
                    if join.screen.endswith("00315298"):
                        join.press("a", after=1.2)
    finally:
        host.stop()
        join.stop()
    if times:
        st = sorted(times)
        run.say(f"{passed} of {args.count} code entries joined; seconds from Join Game to in: median {st[len(st) // 2]:.1f}, "
                f"max {st[-1]:.1f}")
    return passed == args.count


def box_then_ok_quiet(c, timeout=30):
    c.wait(r"menulog: box up", timeout)
    time.sleep(0.6)
    c.press("a", after=0.6)
    c.wait(r"menulog: box answered", 10)


def rematch(args, run):
    """After a match: the host lands on New Game (the mission it picked kept?), the player rejoins by itself, waiting
    for the host; the host's A puts them back in the same lobby with the same code. --count rounds."""
    host = Copy(args.root, args.inst_a, "host")
    join = Copy(args.root, args.inst_b, "join")
    passed = 0
    try:
        host.start()
        time.sleep(1.0)
        join.start()
        to_online(host, run)
        to_online(join, run)
        host.mark()
        host.press("a")
        host.wait_screen(NEW_GAME, 15)
        time.sleep(0.5)
        host.press("right")  # another game type and mission than the defaults, to see whether they are kept
        time.sleep(0.4)
        host.press("down")
        time.sleep(0.4)
        host.press("right")
        time.sleep(0.4)
        host.press("right")
        time.sleep(0.5)
        run.shot(host, "rematch_new_game_first")
        host.press("a")
        host.wait_screen(STAGING, 15)
        code = host.wait(r"the game's code is ([A-Z0-9]+)", 30).group(1)
        join_code(join, run, code)
        joined, m = wait_joined(join)
        if not joined:
            raise Timeout(f"not joined: {m.group(0)}")
        wait_host_sees(host, 1, 30)
        for i in range(args.count):
            t = time.time()
            time.sleep(1.5)
            start_match(host, join, run)
            play_a_little(host, args.play)
            host.mark()
            join.mark()
            quit_match(host)
            join.wait(r"online: left the game", 30)
            time.sleep(1.5)
            join.press("a", after=1.0)  # Continue on "The host Xbox has left the game."
            back = time.time()
            back = time.time()
            m = host.wait(r"the host's New Game again: game type (\d+), mission (\d+)", 90)
            kept = (m.group(1), m.group(2))
            host.wait_screen(STAGING, 30)
            code2 = host.wait(r"the game's code is ([A-Z0-9]+)", 30).group(1)
            run.shot(host, f"rematch{i}_host_back")
            run.shot(join, f"rematch{i}_join_waiting")
            joined, m = wait_joined(join, 60)
            if not joined:
                raise Timeout(f"round {i + 1}: the player did not rejoin: {m.group(0)}")
            wait_host_sees(host, 1, 30)
            rejoin_s = time.time() - back
            time.sleep(1.0)
            run.shot(host, f"rematch{i}_host_lobby")
            run.shot(join, f"rematch{i}_join_lobby")
            passed += 1
            run.say(f"round {i + 1}: ok; code {'same' if code2 == code else 'NEW ' + code2}; game type/mission kept as "
                    f"{kept}; both back in the lobby {rejoin_s:.1f} s after the match ended, {time.time() - t:.0f} s round")
    finally:
        host.stop()
        join.stop()
    return passed == args.count


def rejoin(args, run):
    """A crash, then "Rejoin your last game": the joiner's game is killed in the host's lobby and started again; on
    Online Play's screen it is offered the game back and gets in with A. Then the host's game is killed: started
    again, it offers to host the same game again, with the same code."""
    host = Copy(args.root, args.inst_a, "host")
    join = Copy(args.root, args.inst_b, "join")
    results = {}
    try:
        host.start()
        time.sleep(1.0)
        join.start()
        to_online(host, run)
        to_online(join, run)
        host.mark()
        host.press("a")
        host.wait_screen(NEW_GAME, 15)
        time.sleep(0.5)
        host.press("a")
        host.wait_screen(STAGING, 15)
        code = host.wait(r"the game's code is ([A-Z0-9]+)", 30).group(1)
        join_code(join, run, code)
        if not wait_joined(join)[0]:
            raise Timeout("not joined")
        wait_host_sees(host, 1, 30)
        time.sleep(2.0)
        # the joiner's game dies
        host.mark()
        join.stop()
        run.say("the joiner's game was killed")
        wait_host_sees(host, 0, 60)
        join.start(fresh=False)
        to_online(join, run)
        join.wait(r"offering the last game back \(joined\)", 20)
        time.sleep(1.0)
        run.shot(join, "rejoin_offer")
        t = time.time()
        join.press("a")
        joined, m = wait_joined(join, 40)
        wait_host_sees(host, 1, 30)
        results["joiner_crash_rejoined"] = "pass" if joined else "FAIL"
        run.say(f"the joiner was back in the host's lobby {time.time() - t:.1f} s after its Yes")
        time.sleep(1.5)
        run.shot(join, "rejoin_back_join")
        run.shot(host, "rejoin_back_host")
        # the host's game dies: its room passes to the joiner (host migration), and the host, started again, is
        # offered that game back as a player
        join.mark()
        host.stop()
        run.say("the host's game was killed")
        join.wait(r"the game passes to this player", 30)
        for _ in range(6):  # the game's own "The host Xbox has left the game." box
            time.sleep(1.5)
            join.read()
            if any("online menu: the host left:" in l for l in join.lines[join.cursor:]):
                break
            join.press("a")
        join.wait_screen(STAGING, 40)
        code2 = join.wait(r"the game's code is ([A-Z0-9]+)", 30).group(1)
        results["joiner_hosts_same_code"] = "pass" if code2 == code else f"FAIL (new code {code2})"
        host.start(fresh=False)
        to_online(host, run)
        host.wait(r"offering the last game back \(joined\)", 20)
        time.sleep(1.0)
        run.shot(host, "rehost_offer")
        host.press("a")
        joined, m = wait_joined(host, 40)
        results["old_host_rejoined_as_player"] = "pass" if joined else f"FAIL ({m.group(0)})"
        time.sleep(1.5)
        run.shot(host, "old_host_lobby")
        # alone: a host whose game dies is offered to host it again, with the same code
        host.stop()
        join.stop()
        solo = host
        solo.start()
        to_online(solo, run)
        solo.mark()
        solo.press("a")
        solo.wait_screen(NEW_GAME, 15)
        time.sleep(0.5)
        solo.press("a")
        solo.wait_screen(STAGING, 15)
        code3 = solo.wait(r"the game's code is ([A-Z0-9]+)", 30).group(1)
        time.sleep(2.0)
        solo.stop()
        time.sleep(3.0)
        solo.start(fresh=False)
        to_online(solo, run)
        solo.wait(r"offering the last game back \(hosted\)", 25)
        time.sleep(1.0)
        run.shot(solo, "hostagain_offer")
        solo.press("a")
        solo.wait_screen(STAGING, 40)
        code4 = solo.wait(r"the game's code is ([A-Z0-9]+)", 30).group(1)
        results["lone_host_same_code"] = "pass" if code4 == code3 else f"FAIL (new code {code4})"
        time.sleep(1.5)
        run.shot(solo, "hostagain_lobby")
    finally:
        host.stop()
        join.stop()
    run.say(json.dumps(results, indent=1))
    return all(v == "pass" for v in results.values())


def migrate(args, run):
    """Host migration: three in the host's lobby; the host leaves (--crash: its game is killed, else B); the player
    who came in first hosts the game again under the same code and the other one joins it, with no typing."""
    host = Copy(args.root, args.inst_a, "host")
    heir = Copy(args.root, args.inst_b, "heir")
    third = Copy(args.root, args.inst_c, "third")
    results = {}
    try:
        for c in (host, heir, third):
            c.start()
            time.sleep(1.0)
        for c in (host, heir, third):
            to_online(c, run)
        host.mark()
        host.press("a")
        host.wait_screen(NEW_GAME, 15)
        time.sleep(0.5)
        for key in ("right", "down", "right", "right"):  # not the default game, to see it go with the room
            host.press(key)
            time.sleep(0.4)
        host.press("a")
        host.wait_screen(STAGING, 15)
        code = host.wait(r"the game's code is ([A-Z0-9]+)", 30).group(1)
        join_code(heir, run, code)
        if not wait_joined(heir)[0]:
            raise Timeout("the heir did not join")
        wait_host_sees(host, 1, 30)
        time.sleep(1.0)
        join_code(third, run, code)
        if not wait_joined(third)[0]:
            raise Timeout("the third did not join")
        wait_host_sees(host, 2, 30)
        time.sleep(2.0)
        run.shot(host, "migrate_before")
        heir.mark()
        third.mark()
        t = time.time()
        if args.crash:
            host.stop()
            run.say("the host's game was killed")
        else:
            host.press("b")
            run.say("the host left its lobby (B)")
        heir.wait(r"the game passes to this player", 30)
        third.wait(r"online: the host left the lobby: the game passes to m2", 30)
        for _ in range(6):  # the game's own "The host Xbox has left the game." box
            time.sleep(1.5)
            for c in (heir, third):
                c.read()
                if not any("online menu: the host left:" in l for l in c.lines[c.cursor:]):
                    c.press("a")
            if all(any("online menu: the host left:" in l for l in c.lines[c.cursor:]) for c in (heir, third)):
                break
        m = heir.wait(r"the host's New Game again: game type (\d+), mission (\d+)", 40)
        results["heir_same_game"] = "pass" if (m.group(1), m.group(2)) == ("1", "2") else f"FAIL ({m.group(1)}, {m.group(2)})"
        heir.wait_screen(STAGING, 40)
        code2 = heir.wait(r"the game's code is ([A-Z0-9]+)", 30).group(1)
        results["heir_hosts_same_code"] = "pass" if code2 == code else f"FAIL (new code {code2})"
        joined, m = wait_joined(third, 60)
        results["other_player_rejoined"] = "pass" if joined else f"FAIL ({m.group(0)})"
        wait_host_sees(heir, 1, 30)
        run.say(f"the room passed on: everyone back in a lobby {time.time() - t:.1f} s after the host left")
        time.sleep(1.5)
        run.shot(heir, "migrate_heir_lobby")
        run.shot(third, "migrate_third_lobby")
    finally:
        for c in (host, heir, third):
            c.stop()
    run.say(json.dumps(results, indent=1))
    return all(v == "pass" for v in results.values())


def lanrematch(args, run):
    """LAN after a match: the host comes back into its Staging with the same game, the player joins it again by
    itself (the game's own "host left" box still takes one A). --count rounds."""
    host = Copy(args.root, args.inst_a, "host", exe=args.exe)
    join = Copy(args.root, args.inst_b, "join", exe=args.exe)
    passed = 0
    try:
        host.start()
        time.sleep(1.0)
        join.start()
        to_lan(host, run)
        to_lan(join, run)
        time.sleep(1.0)
        host.mark()
        host.press("y")
        host.wait_screen(NEW_GAME, 15)
        time.sleep(0.5)
        # --defaults: New Game as it comes up (the choices hosted last), so after the match its only press is A, made in
        # the restart's first moments
        for key in () if args.defaults else ("right", "down", "right", "right"):
            host.press(key)
            time.sleep(0.4)
        host.press("a")
        host.wait_screen(STAGING, 15)
        end = time.time() + 40
        tries = 0
        while time.time() < end:
            join.read()
            if join.screen.endswith(STAGING):
                break
            # another copy's game may be listed too (another test on this PC): every other try, the next row
            if tries % 2:
                join.press("down", after=0.5)
            join.press("a", after=1.5)
            if tries % 2:
                join.press("a", after=0.5)  # a box saying why that one can't be joined
            tries += 1
        join.wait_screen(STAGING, 5)
        for i in range(args.count):
            time.sleep(1.5)
            start_match(host, join, run)
            play_a_little(host, args.play)
            host.mark()
            join.mark()
            quit_match(host)
            m = host.wait(r"the host's New Game again: game type (\d+), mission (\d+)", 90)
            run.shot(join, f"lanre{i}_join_box")
            join.read()
            if not any("relaunching into" in l for l in join.lines[join.cursor:]):
                join.press("a", after=1.0)  # the game's own "the host left" box, if still up
            t = time.time()
            kept = (m.group(1), m.group(2))
            try:
                host.wait_screen(STAGING, 30)
            except Timeout:
                run.shot(host, f"lanre{i}_host_stuck")
                time.sleep(30)
                run.shot(host, f"lanre{i}_host_stuck_60s")
                raise
            run.shot(join, f"lanre{i}_join_waiting")
            join.wait(r"the LAN host's game is listed again: joining it", 60)
            join.wait_screen(STAGING, 30)
            time.sleep(1.5)
            run.shot(host, f"lanre{i}_host_lobby")
            run.shot(join, f"lanre{i}_join_lobby")
            passed += 1
            run.say(f"LAN round {i + 1}: ok; game type/mission kept as {kept}; the player back in the host's Staging "
                    f"{time.time() - t:.1f} s after its A on the box")
    finally:
        host.stop()
        join.stop()
    return passed == args.count


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("root")
    ap.add_argument("out")
    ap.add_argument("test")
    ap.add_argument("--exe", default="MechAssault.exe")
    ap.add_argument("--profiles", default="")
    ap.add_argument("--fps", type=int, default=0)
    ap.add_argument("--sizes", default="1280x720,1920x1080,2560x1440,3440x1440,3840x2160")
    ap.add_argument("--inst-c", type=int, default=5)
    ap.add_argument("--inst-a", type=int, default=3)
    ap.add_argument("--inst-b", type=int, default=4)
    ap.add_argument("--count", type=int, default=1)
    ap.add_argument("--play", type=int, default=20)
    ap.add_argument("--watch", type=int, default=0)
    ap.add_argument("--keep", action="store_true")
    ap.add_argument("--crash", action="store_true", help="migrate: the host's game is killed rather than leaving")
    ap.add_argument("--keep-going", action="store_true")
    ap.add_argument("--defaults", action="store_true", help="lanrematch: host New Game as it comes up")
    args = ap.parse_args()
    run = Run(args.out)
    try:
        ok = globals()[args.test](args, run)
    finally:
        if _clip_saved is not None:
            import subprocess
            subprocess.run(["powershell", "-NoProfile", "-Command", "$input | Set-Clipboard"], input=_clip_saved,
                           text=True, check=False)
    sys.exit(0 if ok else 1)


if __name__ == "__main__":
    main()
