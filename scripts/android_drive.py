import os
#!/usr/bin/env python3
"""Drive the Android build over the SR_CTRL test channel and collect performance stats.

Needs SR_CTRL=7777 (and SR_SCHEDSTAT=1 for the scheduler line) in env.cfg on the device.

  python scripts/android_drive.py [--serial S] [--secs N] [--no-launch] [--route new|none]
                                  [--shot out.png] [--env KEY=VAL ...]

Launches the app, walks the menus into gameplay (route "new": new game, cutscenes skipped),
lets it run, then prints the stats lines of run.err that matter for speed:
  audio ... produced: chN X%     (100% = real time)
  SCHEDSTAT, GEGPU stats/time/readbacks by site
"""
import argparse, os, socket, subprocess, sys, time

PKG = "org.t3brecomp.port"
DATA = f"/sdcard/Android/data/{PKG}/files"
ADB = os.path.join(os.environ.get("LOCALAPPDATA", ""), "Android", "Sdk", "platform-tools", "adb.exe")
BTN = {"cross": 0x4000, "circle": 0x2000, "start": 0x8, "select": 0x1, "up": 0x10, "down": 0x40,
       "left": 0x80, "right": 0x20, "tri": 0x1000, "square": 0x8000, "l": 0x100, "r": 0x200}


def adb(serial, *args, check=False):
    return subprocess.run([ADB, "-s", serial, *args], capture_output=True, text=True, check=check,
                          env=dict(os.environ, MSYS_NO_PATHCONV="1")).stdout


class Ctrl:
    def __init__(self, port):
        self.port = port; self.s = None; self.connect()

    def connect(self):
        # adb forward accepts the TCP connection even while nothing listens on the device yet
        # (it then closes it): only a real "ok" reply counts
        for _ in range(90):
            try:
                self.s = socket.create_connection(("127.0.0.1", self.port), timeout=5)
                self.s.sendall(b"vcount\n")
                if self.s.recv(256).startswith(b"ok"): return
            except OSError:
                pass
            self.s = None; time.sleep(1)
        raise RuntimeError("control channel not reachable")

    def cmd(self, line):
        for _ in range(2):
            try:
                self.s.sendall((line + "\n").encode())
                r = self.s.recv(4096)
                if r: return r.decode(errors="replace").strip()
            except OSError:
                pass
            self.connect()
        return ""

    def press(self, names, frames=6, after=0.5):
        m = 0
        for n in names.split("+"): m |= BTN[n]
        self.cmd(f"btn {m:x} {frames}"); time.sleep(after)


def wait_title(serial, timeout=60):
    """Until the logos are over (run.err says 'intro: done'; skip_intro=1) or the timeout."""
    t_end = time.time() + timeout
    while time.time() < t_end:
        if "intro: done" in adb(serial, "shell", f"grep -m1 'intro: done' {DATA}/run.err"): return True
        time.sleep(1)
    return False


def route_new(c, serial=os.environ.get("ANDROID_SERIAL", "ZY22FGSD34")):
    """Title -> new game -> gameplay. Cutscenes skipped with start / cross.
    Timing alone was flaky (start pressed during the logos, the menu cursor then sat on Load
    Game): wait for the title, press start, the menu opens on Load Game, up = New Game."""
    if wait_title(serial):
        time.sleep(4)
        c.press("start", after=4)
    else:                           # intro not skipped: the old blind sequence
        c.press("cross", after=4); c.press("start", after=4)
        c.press("cross", after=2); c.press("cross", after=2)
    c.press("up", after=1.5)
    for _ in range(3): c.press("cross", after=2)
    for _ in range(12):            # skip intro scenes / dialogs
        c.press("start", after=1.2); c.press("cross", after=1.2)
    # the last start + cross leave the pause menu's map open: close both
    c.press("circle", after=1.5); c.press("start", after=2)


def walk(c, secs):
    """Keep the character moving (and the camera turning) so the scene streams and redraws."""
    dirs = [(128, 0), (255, 128), (128, 255), (0, 128)]
    t_end = time.time() + secs; i = 0
    while time.time() < t_end:
        x, y = dirs[i % 4]; i += 1
        c.cmd(f"stick {x} {y} 150")
        c.cmd("btn 20 60")          # right: turn the camera
        time.sleep(2.5)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--serial", default=os.environ.get("ANDROID_SERIAL", "ZY22FGSD34"))
    ap.add_argument("--secs", type=int, default=30)
    ap.add_argument("--port", type=int, default=7777)
    ap.add_argument("--route", default="new")
    ap.add_argument("--no-launch", action="store_true")
    ap.add_argument("--shot", default="")
    ap.add_argument("--walk", action="store_true", help="walk around with the stick while measuring")
    ap.add_argument("--env", nargs="*", action="extend", default=[], help="extra env.cfg lines for this run")
    a = ap.parse_args()
    s = a.serial
    subprocess.run([ADB, "connect", s], capture_output=True)
    if not a.no_launch:
        base = {"SR_CTRL": str(a.port), "SR_SCHEDSTAT": "1"}
        for kv in a.env:
            k, _, v = kv.partition("="); base[k] = v
        cfg = "\n".join(f"{k}={v}" for k, v in base.items()) + "\n"
        tmp = os.path.join(os.environ.get("TEMP", "."), "t3b_env.cfg")
        open(tmp, "w", newline="\n").write(cfg)
        adb(s, "push", tmp, f"{DATA}/env.cfg")
        adb(s, "shell", "am", "force-stop", PKG)
        time.sleep(1)
        adb(s, "shell", "am", "start", "-n", f"{PKG}/.GameActivity")
    adb(s, "forward", f"tcp:{a.port}", "localabstract:t3bctrl")
    c = Ctrl(a.port)
    if a.route == "new" and not a.no_launch: route_new(c, a.serial)
    if a.walk: walk(c, a.secs)
    else: time.sleep(a.secs)
    if a.shot:
        c.cmd(f"shot {DATA}/shot.png"); time.sleep(1.5)
        adb(s, "pull", f"{DATA}/shot.png", a.shot)
    log = adb(s, "shell", "cat", f"{DATA}/run.err")
    keep = ("audio:", "SCHEDSTAT", "GEGPU stats", "GEGPU time", "GEGPU readbacks", "render scale")
    lines = [l for l in log.splitlines() if l.startswith(keep) or "scale" in l.lower()[:40]]
    print("\n".join(lines[-24:]))


if __name__ == "__main__":
    sys.exit(main())
