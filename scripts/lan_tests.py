# mechassault-recomp (developers' tests only, 2026-12-18): LAN / Virtual LAN tests that drive real game copies on this
# PC through the game's own menus (scripts/online_harness.py, the flows in scripts/online_tests.py). Copies run with
# --instance 3, 4, ... (127.0.0.N, the one-PC System Link of xnet.cpp); instance 0 is a copy on the real adapters.
#
#   python scripts/lan_tests.py <test folder (absolute)> <out folder> <test> [options]
# tests: destruction (2 copies, a Destruction match), grinder4 (4 copies, a Grinder game), menu (the Multiplayer menu),
# pings (--count copies in a Staging, the last with --delay ms on all it sends: each copy's pings, screenshots)
import argparse
import os
import re
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from online_harness import Copy, Timeout  # noqa: E402
import online_tests as T  # noqa: E402

EXTRA = {}  # more environment for every copy (--netlog 2: each datagram's bytes in the logs, for captures)
DROP = re.compile(r"xnet: dropped a (\d+) byte datagram from (\S+) to port (\d+): (.*) \((\d+) so far\)")


def drops(c):
    """Every datagram drop the copy's log reports, by reason."""
    c.read()
    out = {}
    for l in c.lines:
        m = DROP.search(l)
        if m:
            out[m.group(4)] = out.get(m.group(4), 0) + 1
    return out


def host_new_game(host, run, rights=0, tag=None):
    """Host from the games list: Y, New Game with the game type `rights` presses Right from the first (Grinder), A."""
    host.mark()
    host.press("y")
    host.wait_screen(T.NEW_GAME, 15)
    time.sleep(0.6)
    for _ in range(rights):
        host.press("right", after=0.5)
    if tag:
        run.shot(host, tag)
    host.press("a")
    host.wait_screen(T.STAGING, 15)


def join_listed(c, run, timeout=40):
    """A on the games list until the copy is in a Staging (another listed game: the next row)."""
    end = time.time() + timeout
    tries = 0
    while time.time() < end:
        c.read()
        if c.screen.endswith(T.STAGING):
            return
        if tries % 2:
            c.press("down", after=0.5)
        c.press("a", after=1.5)
        if tries % 2:
            c.press("a", after=0.5)
        tries += 1
    c.wait_screen(T.STAGING, 5)


def start_match_all(host, joiners, run, timeout=120):
    for j in joiners:
        j.press("x", after=0.3)
    time.sleep(1.5)
    for c in [host] + joiners:
        c.mark()
    host.press("a")
    t = time.time()
    pressed = 1
    playing = set()
    while time.time() < t + timeout and len(playing) < 1 + len(joiners):
        for c in [host] + joiners:
            c.read()
            if any("menulog: in play" in l for l in c.lines[c.cursor:]):
                playing.add(c.name)
        if host.name not in playing and time.time() - t > 8 * pressed and pressed < 3 and host.screen.endswith(T.STAGING):
            host.press("a")
            pressed += 1
        time.sleep(0.3)
    if len(playing) < 1 + len(joiners):
        raise Timeout(f"match did not start: in play {sorted(playing)}")
    return time.time() - t


def report_drops(run, copies):
    bad = False
    for c in copies:
        d = drops(c)
        cap = d.get("over the per-sender cap", 0)
        run.say(f"{c.name}: drops {d if d else 'none'}")
        bad = bad or cap > 0
    return not bad


def destruction(args, run):
    host = Copy(args.root, args.inst_a, "host", exe=args.exe, env=EXTRA)
    join = Copy(args.root, args.inst_b, "join", exe=args.exe, env=EXTRA)
    ok = False
    try:
        host.start()
        time.sleep(1.0)
        join.start()
        T.to_lan(host, run)
        T.to_lan(join, run)
        time.sleep(1.0)
        host_new_game(host, run, rights=args.rights, tag="des_new_game")
        t = time.time()
        join_listed(join, run)
        run.say(f"the joiner is in the host's Staging {time.time() - t:.1f} s after the game was made")
        time.sleep(1.5)
        run.shot(host, "des_host_staging")
        run.shot(join, "des_join_staging")
        took = start_match_all(host, [join], run)
        run.say(f"in play after {took:.1f} s")
        T.play_a_little(host, args.play)
        T.play_a_little(join, 8)
        run.shot(host, "des_host_play")
        run.shot(join, "des_join_play")
        ok = report_drops(run, [host, join])
    finally:
        host.stop()
        join.stop()
    return ok


def grinder4(args, run):
    insts = [args.inst_a, args.inst_b, args.inst_a + 2, args.inst_b + 2]
    copies = [Copy(args.root, n, f"p{i + 1}", exe=args.exe, env=EXTRA) for i, n in enumerate(insts)]
    host, joiners = copies[0], copies[1:]
    ok = False
    try:
        for c in copies:
            c.start()
            time.sleep(1.0)
        for c in copies:
            T.to_lan(c, run)
        time.sleep(1.0)
        host_new_game(host, run, rights=0, tag="grinder_new_game")
        for j in joiners:
            t = time.time()
            join_listed(j, run)
            run.say(f"{j.name} in the host's Staging after {time.time() - t:.1f} s")
        time.sleep(2.0)
        run.shot(host, "grinder_host_staging")
        took = start_match_all(host, joiners, run, timeout=180)
        run.say(f"all 4 in play after {took:.1f} s")
        end = time.time() + args.play
        while time.time() < end:
            for c in copies:
                c.hold("ly", 1500, 30000)
                c.hold("rt", 600)
            time.sleep(2.0)
        for c in copies:
            run.shot(c, f"grinder_{c.name}_play")
        alive = [c.name for c in copies if c.alive()]
        run.say(f"still running: {alive}")
        ok = report_drops(run, copies) and len(alive) == 4
    finally:
        for c in copies:
            c.stop()
    return ok


def reenter(args, run):
    """The Multiplayer menu (LOCAL, LAN / VIRTUAL LAN, ONLINE greyed), the games list, back out to the title and into
    the games list again --count times: the network cleanup logged each time, no restart, the list comes back."""
    c = Copy(args.root, args.inst_a, "solo", exe=args.exe, env=EXTRA)
    ok = True
    try:
        c.start()
        T.to_multiplayer(c, run)
        time.sleep(1.0)
        run.shot(c, "multiplayer_menu")
        c.press("down", after=0.6)
        run.shot(c, "multiplayer_menu_lan")
        c.press("down", after=0.6)  # ONLINE is greyed: the cursor stays on LAN / VIRTUAL LAN
        run.shot(c, "multiplayer_menu_down_again")
        for i in range(args.count):
            c.mark()
            c.press("a")
            # the profile screen the first time, then straight to the games list (lan_menu.cpp)
            c.wait(r"(straight to the games list|menulog: screen 'GoGui Form' vt 00313B18)", 15)
            for _ in range(20):
                c.read()
                if c.screen != T.PROFILE:
                    break
                c.press("a", after=0.9)
            c.wait(r"xnet: bind .* to .*:21001", 20)
            time.sleep(3.0)
            if i == 0:
                run.shot(c, "games_list_empty")
            c.mark()
            for _ in range(4):  # back to the Multiplayer menu, past the profile screen
                c.read()
                if c.screen.startswith(T.MULTIPLAYER):
                    break
                c.press("b", after=1.2)
            m = c.wait(r"xnet: (network cleanup: no sockets left open|\d+ of the title's sockets)", 10)
            c.read()
            restarted = any("Relaunch" in l for l in c.lines[c.cursor - 50:])
            run.say(f"visit {i + 1}: back on {c.screen}; cleanup: '{m.group(1)}'; restarted: {restarted}")
            ok = ok and not restarted and c.screen.startswith(T.MULTIPLAYER)
            c.press("down", after=0.5)  # the cursor back on LAN / VIRTUAL LAN (it may have reset)
            c.read()
    finally:
        c.stop()
    return ok


def profile(args, run):
    """The profile screen only the first time: then Multiplayer > LAN / Virtual LAN goes straight to the games list
    with the profile used last; B in the games list (PROFILE) brings the profile screen back."""
    c = Copy(args.root, args.inst_a, "solo", exe=args.exe, env=EXTRA)
    try:
        os.remove(os.path.join(args.root, f"lan_profile-{args.inst_a}.txt"))
    except OSError:
        pass
    ok = True
    try:
        c.start()
        T.to_multiplayer(c, run)
        c.press("down")
        c.mark()
        c.press("a")
        c.wait_screen(T.PROFILE, 15)
        run.say("first visit: the profile screen")
        time.sleep(1.0)
        run.shot(c, "profile_first_time")
        c.mark()
        for _ in range(6):
            c.press("a", after=0.9)
            c.read()
            if any("remembered for LAN" in l for l in c.lines[c.cursor:]):
                break
        c.wait(r"xnet: bind .*:21001", 15)
        time.sleep(2.0)
        run.shot(c, "games_list_profile_button")
        # B: back to the profile screen (PROFILE)
        c.mark()
        c.press("b", after=1.5)
        c.wait_screen(T.PROFILE, 10)
        run.say("B in the games list: the profile screen again")
        c.press("b", after=1.5)
        c.wait_screen(T.MULTIPLAYER, 10)
        run.say("B on the profile screen: the Multiplayer menu")
        for visit in range(args.count):
            c.press("down", after=0.5)
            c.mark()
            c.press("a")
            c.wait(r"straight to the games list", 10)
            c.wait(r"xnet: bind .*:21001", 15)
            time.sleep(1.5)
            c.read()
            seen = [s for t, s in c.screens if t >= 0]
            run.say(f"visit {visit + 2}: straight to the games list (screen {c.screen})")
            if visit == 0:
                run.shot(c, "games_list_skipped_profile")
            c.mark()
            c.press("b", after=1.5)  # the profile screen
            c.press("b", after=1.5)  # the Multiplayer menu
            c.wait_screen(T.MULTIPLAYER, 10)
    except Timeout as e:
        run.say(f"FAILED: {e}")
        ok = False
    finally:
        c.stop()
    return ok


def browser(args, run):
    """The games list with a game listed (its ping after the players), X (searched again, list cleared), Staging's
    players line on both copies, and the second player leaving and coming back."""
    host = Copy(args.root, args.inst_a, "host", exe=args.exe, env=EXTRA)
    join = Copy(args.root, args.inst_b, "join", exe=args.exe, env=EXTRA)
    ok = True
    try:
        host.start()
        time.sleep(1.0)
        join.start()
        T.to_lan(host, run)
        T.to_lan(join, run)
        time.sleep(1.0)
        run.shot(join, "browser_empty")
        host_new_game(host, run, rights=1)
        time.sleep(4.0)
        run.shot(join, "browser_listed")
        join.mark()
        join.press("x", after=0.15)
        join.wait(r"lan menu: X: searching again", 5)
        run.shot(join, "browser_after_x")
        time.sleep(2.5)
        run.shot(join, "browser_after_x_2s")
        join_listed(join, run)
        time.sleep(2.0)
        run.shot(host, "staging_host")
        run.shot(join, "staging_join")
        # the player leaves (B) and joins again
        join.mark()
        join.press("b", after=3.5)
        run.shot(host, "staging_host_after_leave")
        join_listed(join, run)
        time.sleep(2.0)
        run.shot(host, "staging_host_back")
        ok = report_drops(run, [host, join])
    except Timeout as e:
        run.say(f"FAILED: {e}")
        ok = False
    finally:
        host.stop()
        join.stop()
    return ok


def two_on_profile(c, run, tag=None):
    """The profile screen with a second controller: pad 1 takes Player 1 (A, A), pad 2 Player 2 (A, A), Start."""
    c.hold("2:lx", 50, 0)  # controller 2 plugged in (a centred stick) before its first press
    c.wait_screen(T.PROFILE, 15)
    time.sleep(1.0)
    for control in ["a", "a", "2:a", "2:a"]:
        c.press(control, after=2.0)  # each slot's profile list takes a moment to come up
    if tag:
        run.shot(c, tag)
    c.mark()
    c.press("start", after=1.0)
    c.wait(r"xnet: bind .*:21001", 15)


def local2(args, run):
    """A second local player over LAN: the host copy takes two profiles (pads 1 and 2) and hosts a Destruction game;
    a one-player copy joins it. The games list says 2 players, Staging lists 3, the match starts on both."""
    host = Copy(args.root, args.inst_a, "host2", exe=args.exe, env=EXTRA)
    join = Copy(args.root, args.inst_b, "join", exe=args.exe, env=EXTRA)
    try:
        os.remove(os.path.join(args.root, f"lan_profile-{args.inst_a}.txt"))
    except OSError:
        pass
    ok = True
    try:
        host.start()
        time.sleep(1.0)
        join.start()
        T.to_multiplayer(host, run)
        host.press("down")
        host.press("a")
        two_on_profile(host, run, "local2_profile")
        T.to_lan(join, run)
        time.sleep(1.0)
        host_new_game(host, run, rights=1, tag="local2_new_game")
        time.sleep(4.0)
        run.shot(join, "local2_listed")
        join_listed(join, run)
        time.sleep(2.0)
        run.shot(host, "local2_host_staging")
        run.shot(join, "local2_join_staging")
        took = start_match_all(host, [join], run)
        run.say(f"in play after {took:.1f} s")
        T.play_a_little(host, args.play)
        run.shot(host, "local2_host_play")
        run.shot(join, "local2_join_play")
        ok = report_drops(run, [host, join]) and host.alive() and join.alive()
        # the next visit shows the profile screen again (two players are not remembered)
        ok = ok and not os.path.exists(os.path.join(args.root, f"lan_profile-{args.inst_a}.txt"))
    except Timeout as e:
        run.say(f"FAILED: {e}")
        ok = False
    finally:
        host.stop()
        join.stop()
    return ok


def local2join(args, run):
    """A second local player over LAN, joining: a one-player copy hosts Destruction; a copy with two profiles (pads 1
    and 2) joins it. Staging lists 3, both of the joining copy's players get Ready (X on each pad), the match starts."""
    host = Copy(args.root, args.inst_a, "host", exe=args.exe, env=EXTRA)
    join = Copy(args.root, args.inst_b, "join2", exe=args.exe, env=EXTRA)
    try:
        os.remove(os.path.join(args.root, f"lan_profile-{args.inst_b}.txt"))
    except OSError:
        pass
    ok = True
    try:
        host.start()
        time.sleep(1.0)
        join.start()
        T.to_lan(host, run)
        T.to_multiplayer(join, run)
        join.press("down")
        join.press("a")
        two_on_profile(join, run)
        time.sleep(1.0)
        host_new_game(host, run, rights=1)
        time.sleep(4.0)
        join_listed(join, run)
        time.sleep(2.0)
        join.press("2:x", after=0.5)  # the second player's Ready (start_match_all presses X for the first)
        run.shot(host, "local2join_host_staging")
        run.shot(join, "local2join_join_staging")
        took = start_match_all(host, [join], run)
        run.say(f"in play after {took:.1f} s")
        T.play_a_little(join, args.play)
        run.shot(host, "local2join_host_play")
        run.shot(join, "local2join_join_play")
        ok = report_drops(run, [host, join]) and host.alive() and join.alive()
    except Timeout as e:
        run.say(f"FAILED: {e}")
        ok = False
    finally:
        host.stop()
        join.stop()
    return ok


PING = re.compile(r"lan menu: Staging row (\d+) \(lobby peer (\d+)\): (-?\d+) ms")


def pings(args, run):
    """--count copies (2 to 4) in one Staging, the last with XBE_NETSIM=--delay (each datagram it sends held that
    long): every copy's rows get their pings; screenshots of the games list (with its ping) and of each Staging."""
    n = max(2, min(4, args.count))
    insts = [args.inst_a, args.inst_b, args.inst_a + 2, args.inst_b + 2][:n]
    copies = []
    for i, k in enumerate(insts):
        env = dict(EXTRA)
        if i == n - 1 and args.delay:
            env["XBE_NETSIM"] = str(args.delay)
        copies.append(Copy(args.root, k, f"p{i + 1}", exe=args.exe, env=env))
    host, joiners = copies[0], copies[1:]
    ok = False
    try:
        for c in copies:
            c.start()
            time.sleep(1.0)
        for c in copies:
            T.to_lan(c, run)
        time.sleep(1.0)
        host_new_game(host, run, rights=1)
        time.sleep(5.0)
        run.shot(joiners[-1], "pings_games_list")
        for j in joiners:
            join_listed(j, run)
            run.say(f"{j.name} in the host's Staging")
        time.sleep(args.play)
        for c in copies:
            run.shot(c, f"pings_staging_{c.name}")
        ok = True
        for c in copies:
            c.read()
            last = {}
            for l in c.lines:
                m = PING.search(l)
                if m:
                    last[int(m.group(1))] = int(m.group(3))
            run.say(f"{c.name}: rows' pings {last}")
            ok = ok and any(v >= 0 for v in last.values())
        ok = report_drops(run, copies) and ok
    finally:
        for c in copies:
            c.stop()
    return ok


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("root")
    ap.add_argument("out")
    ap.add_argument("test")
    ap.add_argument("--exe", default="MechAssault.exe")
    ap.add_argument("--inst-a", type=int, default=3)
    ap.add_argument("--inst-b", type=int, default=4)
    ap.add_argument("--play", type=int, default=30)
    ap.add_argument("--count", type=int, default=1)
    ap.add_argument("--rights", type=int, default=1, help="destruction: the game type, Rights from the first")
    ap.add_argument("--delay", type=int, default=0, help="pings: XBE_NETSIM delay (ms) for the last copy")
    ap.add_argument("--netlog", default=None, help="XBE_NETLOG for every copy (2: datagram bytes)")
    args = ap.parse_args()
    run = T.Run(args.out)
    if args.netlog:
        EXTRA["XBE_NETLOG"] = args.netlog
    ok = globals()[args.test](args, run)
    run.say("PASS" if ok else "FAIL")
    sys.exit(0 if ok else 1)


if __name__ == "__main__":
    main()
