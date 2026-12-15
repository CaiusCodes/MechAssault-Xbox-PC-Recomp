# developers' tests: press a list of controls in one copy, logging the screen and a screenshot after each
import os, sys, time
sys.path.insert(0, os.path.dirname(__file__))
from online_harness import Copy
root, inst, out = sys.argv[1], int(sys.argv[2]), sys.argv[3]
steps = sys.argv[4].split(",")
os.makedirs(out, exist_ok=True)
c = Copy(root, inst, "x")
c.start()
try:
    c.wait(r"menulog: screen 'legalese|menulog: screen 'Main Menu", 90)
    time.sleep(2)
    for i, s in enumerate(steps):
        if s.startswith("w"):
            time.sleep(float(s[1:])); continue
        if s.startswith("t:"):
            c.type(s[2:]); time.sleep(0.5)
        else:
            c.press(s, after=1.2)
        c.read()
        print(f"{i:02d} {s:6s} -> {c.screen}", flush=True)
        c.shot(os.path.join(out, f"{i:02d}_{s.replace(':','_')}.png"))
finally:
    for l in c.lines:
        if "online" in l or "menulog" in l: pass
    c.stop()
