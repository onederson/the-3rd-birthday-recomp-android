import os
"""In the running game (already in the street): python bench.py res:fps [res:fps ...]
Per config: set it live, walk 10 s, then 20 s of samples (GPU busy/freq, CPU threads, HFR, SCHEDSTAT)."""
import sys, time, threading
sys.path.insert(0, r"C:\Users\Vendel\Desktop\Projetos\13birthdy\port\scripts")
import android_drive as d
S = os.environ.get("ANDROID_SERIAL", "ZY22FGSD34")
d.adb(S, "forward", "tcp:7777", "localabstract:t3bctrl")
c = d.Ctrl(7777)
SECS = int(__import__("os").environ.get("SECS", "20"))

def walk_bg(stop):
    dirs = [(128, 0), (255, 128), (128, 255), (0, 128)]; i = 0
    while not stop[0]:
        x, y = dirs[i % 4]; i += 1
        c.cmd("btn 20 140"); time.sleep(2.5)

for cfg in sys.argv[1:]:
    res, fps = cfg.split(":")
    c.cmd(f"set res {res}"); time.sleep(1.5); c.cmd(f"set fps {fps}")
    stop = [False]; w = threading.Thread(target=walk_bg, args=(stop,)); w.start()
    time.sleep(10)
    n0 = int(d.adb(S, "shell", f"wc -l < {d.DATA}/run.err").strip() or 0)
    busy, freq = [], []
    tops = []
    t_end = time.time() + SECS
    while time.time() < t_end:
        o = d.adb(S, "shell", "cat /sys/class/kgsl/kgsl-3d0/gpu_busy_percentage /sys/class/kgsl/kgsl-3d0/devfreq/cur_freq").split()
        if len(o) >= 3 and o[0].isdigit(): busy.append(int(o[0])); freq.append(int(o[2]) // 1000000)
        if len(tops) < 1 and time.time() > t_end - SECS / 2:
            tops.append(d.adb(S, "shell", "top -H -b -n 1 -d 2 -o %CPU,TID,NAME -p $(pidof org.t3brecomp.port) | sed -n 5p; top -H -b -n 1 -d 2 -o %CPU,TID,NAME -p $(pidof org.t3brecomp.port) | sed -n 7,12p"))
        time.sleep(0.7)
    stop[0] = True; w.join()
    log = d.adb(S, "shell", f"tail -n +{n0} {d.DATA}/run.err").splitlines()
    temp = d.adb(S, "shell", "cat /sys/class/thermal/thermal_zone0/temp").strip()
    print(f"\n=== res {res}x fps {fps}: GPU busy avg {sum(busy)/max(1,len(busy)):.0f}% (max {max(busy or [0])}%), "
          f"freq MHz min {min(freq or [0])} max {max(freq or [0])}, temp {temp}")
    for t in tops: print(t)
    for l in log:
        if l.startswith(("HFR:", "SCHEDSTAT", "GEGPU time", "hfr", "audio")): print("  " + l[:170])
