import os
"""GPU cost (busy% x MHz) per setting variant, in the running game: python cost.py "label|set k v;set k v" ..."""
import sys, time, threading
sys.path.insert(0, r"C:\Users\Vendel\Desktop\Projetos\13birthdy\port\scripts")
import android_drive as d
S = os.environ.get("ANDROID_SERIAL", "ZY22FGSD34")
d.adb(S, "forward", "tcp:7777", "localabstract:t3bctrl")
c = d.Ctrl(7777)
SECS = 14
def walk_bg(stop):
    dirs = [(128, 0), (255, 128), (128, 255), (0, 128)]; i = 0
    while not stop[0]:
        x, y = dirs[i % 4]; i += 1
        c.cmd("btn 20 140"); time.sleep(2.5)
for arg in sys.argv[1:]:
    label, _, cmds = arg.partition("|")
    for cm in filter(None, cmds.split(";")):
        c.cmd(cm.strip()); time.sleep(1.0)
    stop = [False]; w = threading.Thread(target=walk_bg, args=(stop,)); w.start()
    time.sleep(6)
    v0 = int(c.cmd("vcount").split()[1]); t0 = time.time()
    cost, busy, fr = [], [], []
    while time.time() - t0 < SECS:
        o = d.adb(S, "shell", "cat /sys/class/kgsl/kgsl-3d0/gpu_busy_percentage /sys/class/kgsl/kgsl-3d0/devfreq/cur_freq").split()
        if len(o) >= 3 and o[0].isdigit():
            b, f = int(o[0]), int(o[2]) // 1000000; busy.append(b); fr.append(f); cost.append(b * f / 100)
        time.sleep(0.5)
    v1 = int(c.cmd("vcount").split()[1]); speed = (v1 - v0) / (time.time() - t0) / 59.94 * 100
    stop[0] = True; w.join()
    print(f"{label:28s} GPU {sum(busy)/len(busy):4.0f}% @ {sum(fr)/len(fr):4.0f} MHz  -> cost {sum(cost)/len(cost):5.0f} MHz-equiv  game speed {speed:4.0f}%", flush=True)
