"""Drives the A->B speed-ramp curve check inside AE 2026 (needs %TEMP%\\DragSpeed_debug.flag).

setup.jsx -> (idle hook replays simulated drag 1) -> check.jsx -> (drag 2) -> check.jsx -> report.
Subsequent `AfterFX.exe -r` calls are forwarded to the already-running AE instance.
"""
import os
import subprocess
import sys
import tempfile
import time

AE = r"C:\Program Files\Adobe\Adobe After Effects 2026\Support Files\AfterFX.exe"
ROOT = r"D:\AI_Project\DragSpeed"
SIM = os.path.join(tempfile.gettempdir(), "DragSpeed_simulate_drag.txt")
REPORT = os.path.join(ROOT, "build", "ae_curve_report.txt")


def wait_for(path, timeout, gone=False):
    t0 = time.time()
    while time.time() - t0 < timeout:
        if os.path.exists(path) != gone:
            return True
        time.sleep(0.5)
    return False


def stamp():
    t = time.time()
    return time.strftime("%H:%M:%S", time.localtime(t)) + ".%03d" % int((t % 1) * 1000)


def start_dialog_watch(rr, pid, outdir):
    """Background thread: log the exact first-seen time of every AE dialog + a screenshot.
    Dialogs still open after ~1.5 s are accepted with IDOK so the run never blocks."""
    import threading
    os.makedirs(outdir, exist_ok=True)
    events = []
    stop = threading.Event()

    def run():
        seen = {}
        while not stop.is_set():
            try:
                for hwnd, cls, txt, rc in rr.list_ae_windows(pid):
                    if cls != "#32770":
                        continue
                    if hwnd not in seen:
                        seen[hwnd] = 0
                        png = os.path.join(outdir, "dlg_%s_%x.png" % (stamp().replace(":", "").replace(".", "_"), hwnd))
                        rr.print_window_png(hwnd, png)
                        events.append((stamp(), hex(hwnd), txt, rc, png))
                        print("[dialog] %s hwnd=%x title=%r rect=%s -> %s" % (stamp(), hwnd, txt, rc, png), flush=True)
                    seen[hwnd] += 1
                    # Only the startup crash-recovery prompt (492x284) is answered automatically.
                    # Forging a click on any other AE dialog (e.g. "save changes?") itself raises
                    # "internal verification failure {no current context}", so those are only logged.
                    w, h = rc[2] - rc[0], rc[3] - rc[1]
                    if (w, h) == (492, 284) and seen[hwnd] % 6 == 0:
                        rr.u32.PostMessageW(hwnd, 0x0111, 1, 0)
            except Exception as e:  # window vanished mid-enumeration etc.
                pass
            time.sleep(0.25)

    th = threading.Thread(target=run, daemon=True)
    th.start()
    return events, stop


def quit_ae(proc, timeout=30):
    """Quit AE gracefully (no crash-recovery prompt next launch); kill only as a last resort."""
    if proc.poll() is not None:
        return
    subprocess.Popen([AE, "-r", os.path.join(ROOT, "scripts", "ae_quit.jsx")])
    t0 = time.time()
    while time.time() - t0 < timeout:
        listing = subprocess.run(["tasklist", "/FI", "IMAGENAME eq AfterFX.exe"], capture_output=True,
                                 encoding="mbcs", errors="ignore").stdout or ""
        if "AfterFX.exe" not in listing:
            print("[runner] AE quit gracefully", stamp(), flush=True)
            return
        time.sleep(0.5)
    print("[runner] AE did not quit in time -> killing", flush=True)
    subprocess.run(["taskkill", "/F", "/IM", "AfterFX.exe"], capture_output=True)


def main():
    for f in [REPORT, SIM] + [os.path.join(ROOT, "build", f"curve_step{i}.flag") for i in (1, 2, 3)]:
        if os.path.exists(f):
            os.remove(f)
    sys.path.insert(0, os.path.join(ROOT, "scripts"))
    import ae_win as rr  # window helpers

    print("[runner] start", stamp(), flush=True)
    proc = subprocess.Popen([AE])
    events, stop = start_dialog_watch(rr, proc.pid, os.path.join(ROOT, "build", "dialogs"))
    try:
        t0 = time.time()
        while time.time() - t0 < 180 and not any(
                c.startswith("AE_CApplication") for _, c, _, _ in rr.list_ae_windows(proc.pid)):
            time.sleep(0.5)
        time.sleep(4.0)
        print("[runner] AE ready", stamp(), flush=True)
        subprocess.Popen([AE, "-r", os.path.join(ROOT, "scripts", "ae_curve_setup.jsx")])
        t0 = time.time()
        while time.time() - t0 < 120 and not os.path.exists(os.path.join(ROOT, "build", "curve_step1.flag")):
            time.sleep(0.5)
        print("setup done:", os.path.exists(os.path.join(ROOT, "build", "curve_step1.flag")))
        print("drag 1 consumed:", wait_for(SIM, 30, gone=True))
        time.sleep(2.0)
        for step in (2, 3):
            subprocess.Popen([AE, "-r", os.path.join(ROOT, "scripts", "ae_curve_check.jsx")])
            print(f"check {step - 1} done:", wait_for(os.path.join(ROOT, "build", f"curve_step{step}.flag"), 60))
            if step == 2:
                print("drag 2 consumed:", wait_for(SIM, 30, gone=True))
                time.sleep(2.0)
        time.sleep(3.0)  # let late dialogs surface
        print("[runner] end", stamp(), "dialog events:", len(events), flush=True)
    finally:
        quit_ae(proc)
        stop.set()
    if os.path.exists(REPORT):
        print(open(REPORT, encoding="utf-8", errors="ignore").read())


if __name__ == "__main__":
    main()
