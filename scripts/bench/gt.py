import os
"""GPU ms per game frame by kind, per variant: python gt.py "label|set k v;set k v" ..."""
import sys, time, re
sys.path.insert(0, r"C:\Users\Vendel\Desktop\Projetos\13birthdy\port\scripts")
import android_drive as d
S = os.environ.get("ANDROID_SERIAL", "ZY22FGSD34")
d.adb(S, "forward", "tcp:7777", "localabstract:t3bctrl")
c = d.Ctrl(7777)
for arg in sys.argv[1:]:
    label, _, cmds = arg.partition("|")
    for cm in filter(None, cmds.split(";")):
        c.cmd(cm.strip()); time.sleep(1.0)
    time.sleep(12)
    lines = [l for l in d.adb(S, "shell", f"grep 'GEGPU gpu time' {d.DATA}/run.err | tail -1").splitlines() if l]
    hfr = d.adb(S, "shell", f"grep 'HFR:' {d.DATA}/run.err | tail -1").strip()
    m = re.search(r"total (\d+) ms \| passes (\d+) ms \((\d+)\) \| seeds (\d+) \(\d+\) \| replays (\d+) \((\d+)\) \| out copies (\d+) \(\d+\) \| other (\d+)", lines[-1] if lines else "")
    if not m: print(label, "no data", lines); continue
    tot, pas, npas, seeds, rep, nrep, out, oth = map(int, m.groups())
    print(f"{label:26s} GPU busy {tot/50:4.0f}%  real frame {pas/150:5.2f} ms  per replay {rep/max(1,nrep):5.2f} ms  "
          f"seeds+out {(seeds+out)/150:4.2f} ms/frame  other {oth/150:4.2f}  | {hfr[:70]}", flush=True)
