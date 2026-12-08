# mechassault-recomp: runs a test build (a folder with MechAssault.exe, its DLL, assets, hdd and settings.toml) and
# watches its game windows across relaunches (leaving a mission restarts the process, sdk/runtime/app/handover.cpp).
# Logs every change of the game windows (pid, visibility, rect, minimized, maximized, z order), the foreground and the
# taskbar's shell events (activations, flashes) every ~4 ms to <out>\windows.txt; gives each new process its own pad
# script; can move, maximize or minimize the window and put a small window of its own in front, each at a time into
# each process; screenshots the game windows; at the end stops only that folder's processes. Needs Pillow.
#   python scripts\relaunch_watch.py --dir <test folder> --out runs\relaunch --seconds 215
#       --scripts scripts\pad_quit_mission1.txt scripts\pad_quit_again.txt scripts\pad_quit_again.txt --move 90 200 150
# XBE_BACKGROUND=1 unless --front (the game window then takes the focus as for a player).
import argparse, ctypes, ctypes.wintypes as wt, os, subprocess, sys, time
from PIL import Image

user32 = ctypes.WinDLL("user32", use_last_error=True)
gdi32 = ctypes.WinDLL("gdi32")
kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
dwmapi = ctypes.WinDLL("dwmapi")
user32.SetProcessDpiAwarenessContext(ctypes.c_void_p(-4))

WNDENUMPROC = ctypes.WINFUNCTYPE(wt.BOOL, wt.HWND, wt.LPARAM)
user32.EnumWindows.argtypes = [WNDENUMPROC, wt.LPARAM]
user32.GetForegroundWindow.restype = wt.HWND
user32.SetWindowPos.argtypes = [wt.HWND, wt.HWND, ctypes.c_int, ctypes.c_int, ctypes.c_int, ctypes.c_int, wt.UINT]
user32.GetWindowDC.restype = wt.HDC
user32.GetWindowDC.argtypes = [wt.HWND]
user32.ReleaseDC.argtypes = [wt.HWND, wt.HDC]
user32.PrintWindow.argtypes = [wt.HWND, wt.HDC, wt.UINT]
gdi32.CreateCompatibleDC.restype = wt.HDC
gdi32.CreateCompatibleDC.argtypes = [wt.HDC]
gdi32.CreateCompatibleBitmap.restype = wt.HBITMAP
gdi32.CreateCompatibleBitmap.argtypes = [wt.HDC, ctypes.c_int, ctypes.c_int]
gdi32.SelectObject.restype = wt.HGDIOBJ
gdi32.SelectObject.argtypes = [wt.HDC, wt.HGDIOBJ]
gdi32.DeleteObject.argtypes = [wt.HGDIOBJ]
gdi32.DeleteDC.argtypes = [wt.HDC]
gdi32.GetDIBits.argtypes = [wt.HDC, wt.HBITMAP, wt.UINT, wt.UINT, ctypes.c_void_p, ctypes.c_void_p, wt.UINT]
kernel32.OpenProcess.restype = wt.HANDLE
kernel32.QueryFullProcessImageNameW.argtypes = [wt.HANDLE, wt.DWORD, wt.LPWSTR, ctypes.POINTER(wt.DWORD)]

GAME_CLASSES = ("MechAssault", "MechAssaultSplash")

# shell hook: the taskbar's own events (a window flashing for the focus it could not take, activations)
WNDPROC = ctypes.WINFUNCTYPE(ctypes.c_ssize_t, wt.HWND, wt.UINT, wt.WPARAM, wt.LPARAM)
user32.DefWindowProcW.argtypes = [wt.HWND, wt.UINT, wt.WPARAM, wt.LPARAM]
user32.DefWindowProcW.restype = ctypes.c_ssize_t
user32.CreateWindowExW.restype = wt.HWND
user32.CreateWindowExW.argtypes = [wt.DWORD, wt.LPCWSTR, wt.LPCWSTR, wt.DWORD, ctypes.c_int, ctypes.c_int, ctypes.c_int,
                                   ctypes.c_int, wt.HWND, wt.HMENU, wt.HINSTANCE, wt.LPVOID]
shell_events = []
SHELLHOOK = user32.RegisterWindowMessageW("SHELLHOOK")


def _hook_proc(h, msg, wp, lp):
    if msg == SHELLHOOK:
        shell_events.append((time.perf_counter(), wp & 0x7FFF, wp & 0x8000, lp))
        return 0
    return user32.DefWindowProcW(h, msg, wp, lp)


_hook_proc_ref = WNDPROC(_hook_proc)


class WNDCLASSW(ctypes.Structure):
    _fields_ = [("style", wt.UINT), ("lpfnWndProc", WNDPROC), ("cbClsExtra", ctypes.c_int), ("cbWndExtra", ctypes.c_int),
                ("hInstance", wt.HINSTANCE), ("hIcon", wt.HICON), ("hCursor", wt.HANDLE), ("hbrBackground", wt.HBRUSH),
                ("lpszMenuName", wt.LPCWSTR), ("lpszClassName", wt.LPCWSTR)]


def shell_hook():
    wc = WNDCLASSW()
    wc.lpfnWndProc = _hook_proc_ref
    wc.lpszClassName = "RelaunchWatchHook"
    user32.RegisterClassW(ctypes.byref(wc))
    h = user32.CreateWindowExW(0, "RelaunchWatchHook", "", 0, 0, 0, 0, 0, None, None, None, None)
    user32.RegisterShellHookWindow(h)
    return h


def pump():
    msg = wt.MSG()
    while user32.PeekMessageW(ctypes.byref(msg), None, 0, 0, 1):
        user32.TranslateMessage(ctypes.byref(msg))
        user32.DispatchMessageW(ctypes.byref(msg))


def snapshot():
    found = []
    order = [0]

    def cb(h, _):
        order[0] += 1
        buf = ctypes.create_unicode_buffer(64)
        user32.GetClassNameW(h, buf, 64)
        if buf.value in GAME_CLASSES:
            pid = wt.DWORD()
            user32.GetWindowThreadProcessId(h, ctypes.byref(pid))
            r = wt.RECT()
            user32.GetWindowRect(h, ctypes.byref(r))
            cloak = wt.DWORD()
            dwmapi.DwmGetWindowAttribute(wt.HWND(h), 14, ctypes.byref(cloak), 4)
            style = user32.GetWindowLongW(h, -16) & 0xFFFFFFFF
            found.append(dict(hwnd=h, cls=buf.value, pid=pid.value, vis=bool(user32.IsWindowVisible(h)),
                              rect=(r.left, r.top, r.right - r.left, r.bottom - r.top),
                              min=bool(user32.IsIconic(h)), max=bool(user32.IsZoomed(h)), cloak=cloak.value,
                              style=style, z=order[0]))
        return True

    user32.EnumWindows(WNDENUMPROC(cb), 0)
    fg = user32.GetForegroundWindow()
    return found, fg


def shot(h, path):
    r = wt.RECT()
    user32.GetWindowRect(h, ctypes.byref(r))
    w, hh = r.right - r.left, r.bottom - r.top
    if w <= 0 or hh <= 0:
        return
    wdc = user32.GetWindowDC(h)
    mdc = gdi32.CreateCompatibleDC(wdc)
    bmp = gdi32.CreateCompatibleBitmap(wdc, w, hh)
    old = gdi32.SelectObject(mdc, bmp)
    user32.PrintWindow(h, mdc, 2)
    bi = (ctypes.c_uint32 * 10)(40, w, (-hh) & 0xFFFFFFFF, 1 | (32 << 16), 0, 0, 0, 0, 0, 0)
    buf = ctypes.create_string_buffer(w * hh * 4)
    gdi32.GetDIBits(mdc, bmp, 0, hh, buf, bi, 0)
    gdi32.SelectObject(mdc, old)
    gdi32.DeleteObject(bmp)
    gdi32.DeleteDC(mdc)
    user32.ReleaseDC(h, wdc)
    Image.frombuffer("RGBA", (w, hh), buf, "raw", "BGRA", 0, 1).convert("RGB").save(path)


def image_path(pid):
    h = kernel32.OpenProcess(0x1000, False, pid)
    if not h:
        return None
    n = wt.DWORD(1024)
    b = ctypes.create_unicode_buffer(1024)
    ok = kernel32.QueryFullProcessImageNameW(h, 0, b, ctypes.byref(n))
    kernel32.CloseHandle(h)
    return b.value if ok else None


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--dir", required=True, help="test folder with MechAssault.exe")
    ap.add_argument("--out", required=True)
    ap.add_argument("--seconds", type=float, default=150)
    ap.add_argument("--scripts", nargs="*", default=[], help="pad script for process 1, 2, ...")
    ap.add_argument("--shots", type=float, default=0, help="screenshot every N s (0 none)")
    ap.add_argument("--burst", type=float, default=0, help="after a new game window shows, shots every 0.05 s for N s")
    ap.add_argument("--move", nargs=3, type=float, action="append", default=[],
                    metavar=("T", "X", "Y"), help="at T s into each process, move its window to X,Y")
    ap.add_argument("--front", action="store_true", help="no XBE_BACKGROUND (the window takes the focus)")
    ap.add_argument("--act", nargs=2, action="append", default=[], metavar=("T", "WHAT"),
                    help="at T s into each process: max, min (no activation) or restore its window")
    ap.add_argument("--away", type=float, default=-1,
                    help="at T s into the first process, a small test window of this script's takes the focus")
    a = ap.parse_args()
    shell_hook()
    away = None

    os.makedirs(a.out, exist_ok=True)
    pad = os.path.join(a.out, "pad_current.txt")
    scripts = [open(s).read() for s in a.scripts] or [""]
    open(pad, "w").write(scripts[0])
    env = dict(os.environ)
    env["XBE_PAD_SCRIPT"] = pad
    if not a.front:
        env["XBE_BACKGROUND"] = "1"
    exe = os.path.join(a.dir, "MechAssault.exe")
    log = open(os.path.join(a.out, "windows.txt"), "w")
    t0 = time.perf_counter()
    p = subprocess.Popen([exe], cwd=a.dir, env=env)

    def say(text):
        line = f"{time.perf_counter() - t0:9.3f} {text}"
        log.write(line + "\n")
        log.flush()

    say(f"started pid {p.pid}")
    seen = {}       # pid -> first seen time
    shown = {}      # pid -> time its game window first became visible
    pids_in_order = []
    moved = set()
    last = None
    last_fg = None
    next_shot = 0
    bursts = {}
    while time.perf_counter() - t0 < a.seconds:
        now = time.perf_counter() - t0
        wins, fg = snapshot()
        for w in wins:
            if w["pid"] not in seen:
                seen[w["pid"]] = now
                pids_in_order.append(w["pid"])
                say(f"new process {w['pid']} (#{len(pids_in_order)})")
            if w["cls"] == "MechAssault" and w["vis"] and w["pid"] not in shown:
                shown[w["pid"]] = now
                if a.burst:
                    bursts[w["pid"]] = now + a.burst
        # the next process's pad script, once this one has read its own
        k = len(pids_in_order)
        if k and now - seen[pids_in_order[-1]] > 10 and k < len(scripts) and open(pad).read() != scripts[k]:
            open(pad, "w").write(scripts[k])
            say(f"pad script {k + 1} ready for the next process")
        state = [(w["hwnd"], w["cls"], w["pid"], w["vis"], w["rect"], w["min"], w["max"], w["cloak"], hex(w["style"]))
                 for w in wins]
        zs = " > ".join(f"{w['hwnd']:x}" for w in sorted(wins, key=lambda w: w["z"]) if w["vis"])
        if state != last:
            say("windows: " + "; ".join(
                f"{h:x} {c} pid {pid} {'shown' if v else 'hidden'} {r} {'min ' if mn else ''}{'max ' if mx else ''}"
                f"cloak {cl} style {st}" for h, c, pid, v, r, mn, mx, cl, st in state) + f" | z {zs}")
            last = state
        ours = next((w for w in wins if w["hwnd"] == fg), None)
        fg_text = f"{fg:x} ({ours['cls']} pid {ours['pid']})" if ours else "another program"
        if fg_text != last_fg:
            say(f"foreground: {fg_text}")
            last_fg = fg_text
        for w in wins:
            if w["cls"] != "MechAssault" or not w["vis"]:
                continue
            for t, x, y in a.move:
                key = (w["pid"], t)
                if key not in moved and now - seen[w["pid"]] >= t:
                    moved.add(key)
                    user32.SetWindowPos(w["hwnd"], None, int(x), int(y), 0, 0, 0x0001 | 0x0004 | 0x0010)
                    say(f"moved {w['hwnd']:x} to {int(x)},{int(y)}")
            for t, what in a.act:
                key = (w["pid"], "act", t, what)
                if key not in moved and now - seen[w["pid"]] >= float(t):
                    moved.add(key)
                    user32.ShowWindowAsync(w["hwnd"], {"max": 3, "min": 7, "restore": 9}[what])
                    say(f"{what} {w['hwnd']:x}")
        if a.away >= 0 and away is None and pids_in_order and now - seen[pids_in_order[0]] >= a.away:
            away = subprocess.Popen([sys.executable, "-I", "-c",
                "import tkinter; r=tkinter.Tk(); r.title('relaunch focus test'); r.geometry('320x80+40+40'); "
                "r.after(300, lambda: (r.lift(), r.focus_force())); r.mainloop()"])
            say(f"focus test window started (pid {away.pid})")
        pump()
        while shell_events:
            ts, code, high, lp = shell_events.pop(0)
            names = {1: "created", 2: "destroyed", 4: "activated", 6: "redraw", 5: "getminrect", 13: "monitorchanged"}
            if code in (1, 2, 4, 6, 13) or high:
                ours = next((w for w in wins if w["hwnd"] == lp), None)
                who = f"{lp:x} ({ours['cls']} pid {ours['pid']})" if ours else f"{lp:x}"
                what = "FLASH" if code == 6 and high else ("activated (fullscreen)" if code == 4 and high else names.get(code, code))
                if ours or code in (4,) or high:
                    say(f"shell: {what} {who}")
        burst = any(now < until for until in bursts.values())
        if (a.shots and now >= next_shot) or burst:
            for w in wins:
                if w["cls"] == "MechAssault" and w["vis"] and not w["min"]:
                    try:
                        shot(w["hwnd"], os.path.join(a.out, f"{now:08.2f}_{w['pid']}.png"))
                    except Exception as e:
                        say(f"shot failed: {e}")
            next_shot = now + (0.05 if burst else a.shots)
        if not wins and p.poll() is not None and now > 5:
            say("no game window and the first process has ended")
            break
        time.sleep(0.004)
    # stop only this folder's processes
    folder = os.path.normcase(os.path.abspath(a.dir))
    for pid in set(list(seen) + [p.pid]):
        path = image_path(pid)
        if path and os.path.normcase(os.path.dirname(path)) == folder:
            h = kernel32.OpenProcess(0x0001, False, pid)
            if h:
                kernel32.TerminateProcess(h, 1)
                kernel32.CloseHandle(h)
                say(f"stopped {pid}")
    if away is not None:
        away.kill()
    say("done")


if __name__ == "__main__":
    main()
