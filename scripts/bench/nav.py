import os
import sys,time
sys.path.insert(0, r"C:\Users\Vendel\Desktop\Projetos\13birthdy\port\scripts")
import android_drive as d
c=d.Ctrl(7777)
for a in sys.argv[1:]:
    if a.startswith("w"): time.sleep(float(a[1:]))
    else: c.press(a, after=1.0)
c.cmd("shot /sdcard/Android/data/org.t3brecomp.port/files/shot.png"); time.sleep(1.2)
d.adb(os.environ.get("ANDROID_SERIAL", "ZY22FGSD34"),"pull","/sdcard/Android/data/org.t3brecomp.port/files/shot.png",r"nav.png")
