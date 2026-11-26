"""Control experiment: run a JSX in AE and record every dialog (time + screenshot).
Usage: python run_ae_dialog_probe.py <script.jsx> <ready_flag_path> <seconds_after_ready> [--no-dragspeed]
--no-dragspeed temporarily renames the DragSpeed .aex files to .aex.off (restored afterwards).
"""
import os
import subprocess
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import run_ae_curve_test as rc  # noqa: E402  (dialog watcher + stamp)
import ae_win as rr               # noqa: E402

AE = rc.AE
PLUG = r"C:\Program Files\Adobe\Adobe After Effects 2026\Support Files\Plug-ins\DragSpeed"


def main():
    jsx, flag, after = sys.argv[1], sys.argv[2], float(sys.argv[3])
    disable = "--no-dragspeed" in sys.argv
    renamed = []
    if os.path.exists(flag):
        os.remove(flag)
    try:
        if disable:
            for n in ("DragSpeed.aex", "DragSpeedHook.aex"):
                src = os.path.join(PLUG, n)
                if os.path.exists(src):
                    os.replace(src, src + ".off")
                    renamed.append(src)
            print("[probe] DragSpeed disabled:", [os.path.basename(r) for r in renamed], flush=True)
        print("[probe] start", rc.stamp(), flush=True)
        proc = subprocess.Popen([AE])  # start plain, send the script once AE is ready
        events, stop = rc.start_dialog_watch(rr, proc.pid, os.path.join(rc.ROOT, "build", "dialogs_probe"))
        try:
            t1 = time.time()
            while time.time() - t1 < 180 and not any(
                    c.startswith("AE_CApplication") for _, c, _, _ in rr.list_ae_windows(proc.pid)):
                time.sleep(0.5)
            time.sleep(4.0)
            print("[probe] AE ready, sending script", rc.stamp(), flush=True)
            subprocess.Popen([AE, "-r", jsx])
            t0 = time.time()
            while time.time() - t0 < 120 and not os.path.exists(flag):
                time.sleep(0.5)
            print("[probe] script finished:", os.path.exists(flag), rc.stamp(), flush=True)
            time.sleep(after)
            print("[probe] end", rc.stamp(), "dialog events:", len(events), flush=True)
        finally:
            rc.quit_ae(proc)
            stop.set()
            time.sleep(1.0)
    finally:
        for src in renamed:
            if os.path.exists(src + ".off"):
                os.replace(src + ".off", src)
        if renamed:
            print("[probe] DragSpeed restored:", all(os.path.exists(r) for r in renamed), flush=True)


if __name__ == "__main__":
    main()
