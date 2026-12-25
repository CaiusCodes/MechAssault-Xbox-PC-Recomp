# mechassault-recomp (developers' tests only, 2026-12-15): drives real game copies on this PC through the game's own
# menus for Online Play and LAN tests. Each copy runs with:
#   XBE_PAD_LIVE   a file this harness appends presses to (src/common/pad_script.cpp, LivePad)
#   XBE_MENULOG    the game logs each screen as it comes up (src/game/online_menu.cpp, LogScreen)
#   XBE_NETLOG     the host's log names its game's pass code (sdk/runtime/xdk/online.cpp)
#   XBE_BACKGROUND its window never takes the focus
# so a test waits for a screen before it presses anything, instead of guessing how long the game takes. Nothing here
# is in a player's build: the switches are environment variables a player never sets.
#
# Library: Copy (one game copy), plus helpers for screenshots and process statistics. Flows (host, join, ...) live in
# scripts/online_tests.py.
import ctypes
import ctypes.wintypes as wt
import os
import re
import subprocess
import time

user32 = ctypes.WinDLL("user32", use_last_error=True)
gdi32 = ctypes.WinDLL("gdi32")
kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
psapi = ctypes.WinDLL("psapi")

EnumWindowsProc = ctypes.WINFUNCTYPE(wt.BOOL, wt.HWND, wt.LPARAM)
user32.GetWindowTextW.argtypes = [wt.HWND, wt.LPWSTR, ctypes.c_int]
user32.GetWindowThreadProcessId.argtypes = [wt.HWND, ctypes.POINTER(wt.DWORD)]
user32.PrintWindow.argtypes = [wt.HWND, wt.HDC, wt.UINT]
user32.GetWindowRect.argtypes = [wt.HWND, ctypes.POINTER(wt.RECT)]
user32.GetClientRect.argtypes = [wt.HWND, ctypes.POINTER(wt.RECT)]
user32.IsWindowVisible.argtypes = [wt.HWND]
user32.PostMessageW.argtypes = [wt.HWND, wt.UINT, wt.WPARAM, wt.LPARAM]
user32.SetWindowPos.argtypes = [wt.HWND, wt.HWND, ctypes.c_int, ctypes.c_int, ctypes.c_int, ctypes.c_int, wt.UINT]
kernel32.OpenProcess.restype = wt.HANDLE
kernel32.OpenProcess.argtypes = [wt.DWORD, wt.BOOL, wt.DWORD]
kernel32.CloseHandle.argtypes = [wt.HANDLE]
kernel32.GetProcessHandleCount.argtypes = [wt.HANDLE, ctypes.POINTER(wt.DWORD)]
kernel32.GetProcessTimes.argtypes = [wt.HANDLE] + [ctypes.POINTER(wt.FILETIME)] * 4
kernel32.TerminateProcess.argtypes = [wt.HANDLE, wt.UINT]
kernel32.GetExitCodeProcess.argtypes = [wt.HANDLE, ctypes.POINTER(wt.DWORD)]


class PROCESS_MEMORY_COUNTERS_EX(ctypes.Structure):
    _fields_ = [("cb", wt.DWORD), ("PageFaultCount", wt.DWORD), ("PeakWorkingSetSize", ctypes.c_size_t),
                ("WorkingSetSize", ctypes.c_size_t), ("QuotaPeakPagedPoolUsage", ctypes.c_size_t),
                ("QuotaPagedPoolUsage", ctypes.c_size_t), ("QuotaPeakNonPagedPoolUsage", ctypes.c_size_t),
                ("QuotaNonPagedPoolUsage", ctypes.c_size_t), ("PagefileUsage", ctypes.c_size_t),
                ("PeakPagefileUsage", ctypes.c_size_t), ("PrivateUsage", ctypes.c_size_t)]


psapi.GetProcessMemoryInfo.argtypes = [wt.HANDLE, ctypes.POINTER(PROCESS_MEMORY_COUNTERS_EX), wt.DWORD]

PROCESS_QUERY_LIMITED_INFORMATION = 0x1000
PROCESS_TERMINATE = 0x0001
PROCESS_VM_READ = 0x0010


def windows_titled(title):
    """(hwnd, pid) of every visible top-level window whose title is exactly title."""
    found = []

    def cb(hwnd, _):
        buf = ctypes.create_unicode_buffer(256)
        user32.GetWindowTextW(hwnd, buf, 256)
        if buf.value == title and user32.IsWindowVisible(hwnd):
            pid = wt.DWORD()
            user32.GetWindowThreadProcessId(hwnd, ctypes.byref(pid))
            found.append((hwnd, pid.value))
        return True

    user32.EnumWindows(EnumWindowsProc(cb), 0)
    return found


def screenshot(hwnd, path):
    """The window's client area into a PNG (PrintWindow: works while it is covered, never takes the focus)."""
    from PIL import Image
    r = wt.RECT()
    if not user32.GetWindowRect(hwnd, ctypes.byref(r)):
        return False
    w, h = r.right - r.left, r.bottom - r.top
    if w <= 0 or h <= 0:
        return False
    hdc = user32.GetDC(hwnd)
    mem = gdi32.CreateCompatibleDC(hdc)
    bmp = gdi32.CreateCompatibleBitmap(hdc, w, h)
    gdi32.SelectObject(mem, bmp)
    ok = user32.PrintWindow(hwnd, mem, 2)
    class BITMAPINFOHEADER(ctypes.Structure):
        _fields_ = [("biSize", wt.DWORD), ("biWidth", wt.LONG), ("biHeight", wt.LONG), ("biPlanes", wt.WORD),
                    ("biBitCount", wt.WORD), ("biCompression", wt.DWORD), ("biSizeImage", wt.DWORD),
                    ("biXPelsPerMeter", wt.LONG), ("biYPelsPerMeter", wt.LONG), ("biClrUsed", wt.DWORD),
                    ("biClrImportant", wt.DWORD)]
    bi = BITMAPINFOHEADER()
    bi.biSize = ctypes.sizeof(bi)
    bi.biWidth, bi.biHeight, bi.biPlanes, bi.biBitCount = w, -h, 1, 32
    buf = ctypes.create_string_buffer(w * h * 4)
    gdi32.GetDIBits(mem, bmp, 0, h, buf, ctypes.byref(bi), 0)
    gdi32.DeleteObject(bmp)
    gdi32.DeleteDC(mem)
    user32.ReleaseDC(hwnd, hdc)
    if not ok:
        return False
    img = Image.frombuffer("RGBA", (w, h), buf, "raw", "BGRA", 0, 1).convert("RGB")
    # the client area only: the frame's title bar and borders cut away
    c = wt.RECT()
    user32.GetClientRect(hwnd, ctypes.byref(c))
    pt = wt.POINT(0, 0)
    user32.ClientToScreen(hwnd, ctypes.byref(pt))
    ox, oy = pt.x - r.left, pt.y - r.top
    img = img.crop((ox, oy, ox + c.right, oy + c.bottom))
    img.save(path)
    return True


def filetime_s(ft):
    return ((ft.dwHighDateTime << 32) | ft.dwLowDateTime) / 1e7


def process_stats(pid):
    """Working set and private bytes (MB), handles, CPU seconds; None once it is gone."""
    h = kernel32.OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_VM_READ, False, pid)
    if not h:
        return None
    try:
        code = wt.DWORD()
        kernel32.GetExitCodeProcess(h, ctypes.byref(code))
        if code.value != 259:  # STILL_ACTIVE
            return None
        pmc = PROCESS_MEMORY_COUNTERS_EX()
        pmc.cb = ctypes.sizeof(pmc)
        psapi.GetProcessMemoryInfo(h, ctypes.byref(pmc), pmc.cb)
        handles = wt.DWORD()
        kernel32.GetProcessHandleCount(h, ctypes.byref(handles))
        c, e, k, u = wt.FILETIME(), wt.FILETIME(), wt.FILETIME(), wt.FILETIME()
        kernel32.GetProcessTimes(h, ctypes.byref(c), ctypes.byref(e), ctypes.byref(k), ctypes.byref(u))
        return {"ws_mb": pmc.WorkingSetSize / 2**20, "private_mb": pmc.PrivateUsage / 2**20,
                "handles": handles.value, "cpu_s": filetime_s(k) + filetime_s(u)}
    finally:
        kernel32.CloseHandle(h)


def thread_count(pid):
    class THREADENTRY32(ctypes.Structure):
        _fields_ = [("dwSize", wt.DWORD), ("cntUsage", wt.DWORD), ("th32ThreadID", wt.DWORD),
                    ("th32OwnerProcessID", wt.DWORD), ("tpBasePri", wt.LONG), ("tpDeltaPri", wt.LONG),
                    ("dwFlags", wt.DWORD)]
    kernel32.CreateToolhelp32Snapshot.restype = wt.HANDLE
    snap = kernel32.CreateToolhelp32Snapshot(0x4, 0)
    te = THREADENTRY32()
    te.dwSize = ctypes.sizeof(te)
    n = 0
    if kernel32.Thread32First(snap, ctypes.byref(te)):
        while True:
            if te.th32OwnerProcessID == pid:
                n += 1
            if not kernel32.Thread32Next(snap, ctypes.byref(te)):
                break
    kernel32.CloseHandle(snap)
    return n


def kill_pid(pid):
    h = kernel32.OpenProcess(PROCESS_TERMINATE, False, pid)
    if h:
        kernel32.TerminateProcess(h, 1)
        kernel32.CloseHandle(h)


class Timeout(Exception):
    pass


class Copy:
    """One game copy (--instance n) in the test folder root."""

    def __init__(self, root, inst, name, exe="MechAssault.exe", env=None, log=print):
        self.root, self.inst, self.name, self.exe = root, inst, name, exe
        self.env = dict(env or {})
        self.live = os.path.join(root, f"live-{inst}.txt")
        # a developer's folder keeps its logs in logs\, a player's package in resources\logs\
        logs = os.path.join(root, "resources", "logs")
        logs = logs if os.path.isdir(os.path.join(root, "resources", "runtime")) else os.path.join(root, "logs")
        self.logfile = os.path.join(logs, f"mechassault-{inst}.log" if inst > 1 else "mechassault.log")
        self.proc = None
        self.pos = 0
        self.lines = []      # every log line read so far
        self.cursor = 0      # waits look at lines from here on
        self.screen = ""     # the screen now up (menulog)
        self.screens = []    # (time, screen) as they came
        self.pids = set()
        self.say = log
        self.t0 = 0.0

    # ---- process
    def start(self, fresh=True):
        open(self.live, "w").close()
        if fresh:  # no "Rejoin your last game" left over from an earlier run
            try:
                os.remove(os.path.join(self.root, f"online_last-{self.inst}.txt" if self.inst > 1 else "online_last.txt"))
            except OSError:
                pass
        if os.path.exists(self.logfile):
            try:
                os.remove(self.logfile)
            except OSError:
                pass
        env = dict(os.environ)
        env.update({"XBE_PAD_LIVE": self.live, "XBE_MENULOG": "1", "XBE_NETLOG": "1", "XBE_BACKGROUND": "1",
                    "XBE_LOG_LEVEL": "info", "XBE_PERF": "1"})
        env.pop("XBE_PAD_SCRIPT", None)
        env.update(self.env)
        for k in [k for k, v in env.items() if v is None]:  # env={"XBE_NETLOG": None} leaves a switch off
            env.pop(k)
        # instance 0: no --instance, so the copy uses this PC's real network adapters (one such copy per PC)
        args = [os.path.join(self.root, self.exe)] + (["--instance", str(self.inst)] if self.inst else [])
        self.proc = subprocess.Popen(args, cwd=self.root, env=env)
        self.pids.add(self.proc.pid)
        self.pos, self.lines, self.cursor, self.screen, self.screens = 0, [], 0, "", []
        self.t0 = time.time()

    def window(self):
        w = windows_titled(f"MechAssault [{self.inst}]") if self.inst > 1 else windows_titled("MechAssault")
        for hwnd, pid in w:
            self.pids.add(pid)
        return w[0] if w else (None, None)

    def pid(self):
        _, pid = self.window()
        return pid

    def alive(self):
        if self.proc and self.proc.poll() is None:
            return True
        return self.window()[0] is not None

    def stop(self):
        self.window()
        for pid in list(self.pids):
            kill_pid(pid)
        if self.proc:
            try:
                self.proc.wait(5)
            except Exception:
                pass
        # a relaunched copy started after our last look
        time.sleep(0.5)
        try:
            exe = os.path.abspath(os.path.join(self.root, self.exe)).lower()
            out = subprocess.run(["powershell", "-NoProfile", "-Command",
                                  "Get-CimInstance Win32_Process -Filter \"Name='MechAssault.exe'\" | "
                                  "ForEach-Object { \"$($_.ProcessId)|$($_.ExecutablePath)|$($_.CommandLine)\" }"],
                                 capture_output=True, text=True, timeout=20).stdout
            for line in out.splitlines():
                parts = line.split("|", 2)
                if len(parts) == 3 and parts[1].lower() == exe and f"--instance {self.inst}" in parts[2]:
                    kill_pid(int(parts[0]))
        except Exception:
            pass
        for _, pid in (windows_titled(f"MechAssault [{self.inst}]") if self.inst > 1 else []):
            kill_pid(pid)

    # ---- log
    def read(self):
        try:
            with open(self.logfile, "rb") as f:
                f.seek(self.pos)
                data = f.read()
        except OSError:
            return
        if not data:
            return
        cut = data.rfind(b"\n")
        if cut < 0:
            return
        self.pos += cut + 1
        for raw in data[:cut].split(b"\n"):
            line = raw.decode("utf-8", "replace").rstrip("\r")
            self.lines.append(line)
            m = re.search(r"menulog: screen '(.*)' vt ([0-9A-F]+)", line)
            if m:
                self.screen = f"{m.group(1)}@{m.group(2)}"
                self.screens.append((time.time() - self.t0, self.screen))

    def mark(self):
        """Later waits look only at what the log says from now on."""
        self.read()
        self.cursor = len(self.lines)

    def wait(self, pattern, timeout=30, every=0.1):
        rx = re.compile(pattern)
        end = time.time() + timeout
        while True:
            self.read()
            for i in range(self.cursor, len(self.lines)):
                m = rx.search(self.lines[i])
                if m:
                    self.cursor = i + 1
                    return m
            if time.time() > end:
                raise Timeout(f"{self.name}: no '{pattern}' within {timeout} s (screen {self.screen})")
            if self.proc and self.proc.poll() is not None and not self.window()[0]:
                raise Timeout(f"{self.name}: the game ended (exit {self.proc.returncode}) waiting for '{pattern}'")
            time.sleep(every)

    def wait_any(self, patterns, timeout=30):
        """The index of the first of patterns the log says, and its match."""
        rxs = [re.compile(p) for p in patterns]
        end = time.time() + timeout
        while True:
            self.read()
            for i in range(self.cursor, len(self.lines)):
                for k, rx in enumerate(rxs):
                    m = rx.search(self.lines[i])
                    if m:
                        self.cursor = i + 1
                        return k, m
            if time.time() > end:
                raise Timeout(f"{self.name}: none of {patterns} within {timeout} s (screen {self.screen})")
            time.sleep(0.1)

    def wait_screen(self, name, timeout=30):
        """name: a screen's layout name, or name@vtable."""
        end = time.time() + timeout
        while True:
            self.read()
            if self.screen == name or self.screen.split("@")[0] == name or self.screen.endswith("@" + name):
                return
            if time.time() > end:
                raise Timeout(f"{self.name}: screen {name} not up within {timeout} s (screen {self.screen})")
            time.sleep(0.1)

    # ---- input
    def _live(self, line):
        with open(self.live, "a") as f:
            f.write(line + "\n")

    def press(self, control, hold=150, after=0.45, value=None):
        self._live(f"{control} {hold}" + (f" {value}" if value is not None else ""))
        time.sleep(hold / 1000 + after)

    def hold(self, control, ms, value=None):
        self._live(f"{control} {ms}" + (f" {value}" if value is not None else ""))

    def char(self, c):
        self._live(f"char {c if isinstance(c, int) else ord(c)}")

    def type(self, text, every=0.08):
        for c in text:
            self.char(c)
            time.sleep(every)

    def shot(self, path):
        hwnd, _ = self.window()
        return bool(hwnd) and screenshot(hwnd, path)

    def stats(self):
        pid = self.pid()
        if not pid:
            return None
        s = process_stats(pid)
        if s:
            s["threads"] = thread_count(pid)
            s["pid"] = pid
        return s
