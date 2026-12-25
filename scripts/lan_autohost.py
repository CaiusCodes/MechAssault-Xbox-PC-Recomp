# mechassault-recomp (developers' tests only): issue #18, the LAN games list hosting by itself after a campaign mission.
#
#   python scripts/lan_autohost.py <test folder (absolute)> <out folder> [--missions N] [--inst N]
#
# One copy: Multiplayer > LAN / Virtual LAN, Y and on to Staging (a hosted lobby), B back to the title menu; then
# N times: a campaign mission, Quit Mission (the game restarts), back to the title, Multiplayer > LAN / Virtual LAN,
# and hands off for 8 seconds. PASS when the games list stays up each time (no New Game, no Staging).
import argparse
import os
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from online_harness import Copy, Timeout  # noqa: E402
import online_tests as T  # noqa: E402

SELECT_MISSION = "@00312930"  # Select Mission (its menulog name is '?'); Mission 1 two down with unlock_campaign
PLAY_MENU = "@00311D68"  # the empty menu that is up in play (first_person.cpp kPlayMenu)
TITLE = [""]  # the title menu's screen, as the first visit saw it


def screens_since(c, n):
    return [s for _, s in c.screens[n:]]


def to_title(c, run, timeout=40):
    """B until the title menu (Main Menu) is up."""
    end = time.time() + timeout
    while time.time() < end:
        c.read()
        if c.screen == TITLE[0]:
            return
        c.press("b", after=1.5)
    raise Timeout(f"{c.name}: never got back to the title menu (screen {c.screen})")


def mission_and_quit(c, run, i):
    """Title > Campaign > ... until in play (Mission 1: 2 down in Select Mission), then Quit Mission."""
    c.mark()
    c.press("a", after=2.0)  # Campaign
    downs_done = False
    end = time.time() + 150
    while time.time() < end:
        c.read()
        if c.screen.endswith(PLAY_MENU):
            break
        if not downs_done and c.screen.endswith(SELECT_MISSION):
            time.sleep(1.0)
            c.press("down", after=0.5)
            c.press("down", after=0.5)
            downs_done = True
        c.press("a", after=2.5)
    else:
        raise Timeout(f"{c.name}: mission {i}: never in play (screen {c.screen}; seen {screens_since(c, 0)[-8:]})")
    time.sleep(10.0)
    run.shot(c, f"mission_{i}_play")
    c.mark()
    c.press("start", after=1.5)
    for _ in range(4):
        c.press("down", after=0.4)
    c.press("a", after=1.2)
    c.press("a", after=1.0)
    c.wait(r"Relaunched", 90)
    run.say(f"mission {i}: quit, the game restarted")


def open_lan_and_wait(c, run, i, hands_off=8.0):
    c.mark()
    to_title(c, run, timeout=90)
    time.sleep(1.0)
    c.press("down")
    c.press("a")
    c.wait_screen(T.MULTIPLAYER, 15)
    time.sleep(0.6)
    c.press("down")
    n = len(c.screens)
    c.mark()
    c.press("a")
    m = c.wait(r"online menu: the LAN games list \(restarted (\d), role '([A-Z]*)', row '(.*)'\)", 20)
    run.say(f"after mission {i}: games list (restarted {m.group(1)}, role '{m.group(2)}', row '{m.group(3)}')")
    time.sleep(hands_off)
    c.read()
    after = screens_since(c, n)
    hosted = any(s.endswith(T.NEW_GAME) or s.endswith(T.STAGING) for s in after)
    auto = any("the host back to its lobby" in l or "joining the host's game again" in l for l in c.lines[c.cursor:])
    run.shot(c, f"after_mission_{i}_lan")
    run.say(f"after mission {i}: screens {after}; hosted by itself: {hosted}; rejoin/lobby line: {auto}")
    bad = hosted or auto
    to_title(c, run)
    return not bad


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("root")
    ap.add_argument("out")
    ap.add_argument("--missions", type=int, default=2)
    ap.add_argument("--inst", type=int, default=5)
    ap.add_argument("--exe", default="MechAssault.exe")
    args = ap.parse_args()
    run = T.Run(args.out)
    c = Copy(args.root, args.inst, "solo", exe=args.exe)
    ok = True
    try:
        c.start()
        T.to_main_menu(c, run)
        c.read()
        TITLE[0] = c.screen
        run.say(f"the title menu is '{TITLE[0]}'")
        c.mark()
        c.press("down")
        c.press("a")
        c.wait_screen(T.MULTIPLAYER, 15)
        time.sleep(0.6)
        c.press("down")
        c.mark()
        c.press("a")
        k, _ = c.wait_any([r"menulog: screen '.*' vt 00313B18", r"straight to the games list"], 15)
        if k == 0:
            T.through_profile(c, run, "GoGui Form")
            end = time.time() + 20
            while time.time() < end:
                c.read()
                if c.screen != T.PROFILE and c.screen.startswith("GoGui Form"):
                    break
                c.press("a", after=0.9)
        c.wait(r"xnet: bind .*:21001", 15)
        time.sleep(1.0)
        c.mark()
        c.press("y")
        c.wait_screen(T.NEW_GAME, 15)
        time.sleep(0.6)
        c.press("a")
        c.wait_screen(T.STAGING, 15)
        time.sleep(2.5)  # Staging keeps the role once a second
        run.shot(c, "staging_hosted")
        to_title(c, run)
        run.say(f"hosted a lobby and left it: back on {c.screen}")
        for i in range(1, args.missions + 1):
            time.sleep(1.0)
            mission_and_quit(c, run, i)
            ok = open_lan_and_wait(c, run, i) and ok
    except Timeout as e:
        run.say(f"FAILED: {e}")
        ok = False
    finally:
        c.stop()
    run.say("PASS" if ok else "FAIL (the games list hosted or rejoined by itself)")
    sys.exit(0 if ok else 1)


if __name__ == "__main__":
    main()
