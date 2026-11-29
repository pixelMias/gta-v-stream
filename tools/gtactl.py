#!/usr/bin/env python3
"""Fernsteuerung für GTA V auf dem Z440 (X11): Screenshot, Tasten an das GTA-Fenster, Neustart.
Keine Installation nötig: Tasten über libXtst (ctypes), Screenshot über ffmpeg x11grab, Fenster über wmctrl.

  gtactl.py shot [datei.jpg]        Bildschirmfoto (960 px breit)
  gtactl.py key Return [Return …]   Tasten an GTA (Fenster wird vorher nach vorn geholt), 0,4 s Abstand
  gtactl.py hold w 2.5              Taste 2,5 s halten
  gtactl.py click 880 571            Linksklick, Koordinaten wie im Screenshot (960 px breit)
  gtactl.py restart                 GTA beenden und über Steam neu starten
  gtactl.py running                 läuft GTA?
"""
import ctypes, subprocess, sys, time

WINDOW = "Grand Theft Auto V"
APP_ID = "271590"


def x11():
    xlib = ctypes.cdll.LoadLibrary("libX11.so.6")
    xtst = ctypes.cdll.LoadLibrary("libXtst.so.6")
    xlib.XOpenDisplay.restype = ctypes.c_void_p
    xlib.XKeysymToKeycode.argtypes = [ctypes.c_void_p, ctypes.c_ulong]
    xlib.XStringToKeysym.restype = ctypes.c_ulong
    xlib.XStringToKeysym.argtypes = [ctypes.c_char_p]
    xlib.XFlush.argtypes = [ctypes.c_void_p]
    xtst.XTestFakeKeyEvent.argtypes = [ctypes.c_void_p, ctypes.c_uint, ctypes.c_int, ctypes.c_ulong]
    display = xlib.XOpenDisplay(b":0")
    if not display:
        sys.exit("kein X-Display :0")
    return xlib, xtst, display


def focus():
    subprocess.run(["wmctrl", "-a", WINDOW], check=False)
    time.sleep(0.4)


def press(names, hold=0.08, gap=0.4):
    xlib, xtst, d = x11()
    focus()
    for name in names:
        sym = xlib.XStringToKeysym(name.encode())
        if not sym:
            sys.exit(f"unbekannte Taste {name} (X11-Namen: Return, Escape, space, w, F9, Up …)")
        code = xlib.XKeysymToKeycode(d, sym)
        xtst.XTestFakeKeyEvent(d, code, 1, 0); xlib.XFlush(d)
        time.sleep(hold)
        xtst.XTestFakeKeyEvent(d, code, 0, 0); xlib.XFlush(d)
        time.sleep(gap)


def click(x, y):
    xlib, xtst, d = x11()
    xlib.XDefaultScreen.argtypes = [ctypes.c_void_p]
    xlib.XDisplayWidth.argtypes = [ctypes.c_void_p, ctypes.c_int]
    scale = xlib.XDisplayWidth(d, xlib.XDefaultScreen(d)) / 960
    focus()
    xtst.XTestFakeMotionEvent.argtypes = [ctypes.c_void_p, ctypes.c_int, ctypes.c_int, ctypes.c_int, ctypes.c_ulong]
    xtst.XTestFakeButtonEvent.argtypes = [ctypes.c_void_p, ctypes.c_uint, ctypes.c_int, ctypes.c_ulong]
    xtst.XTestFakeMotionEvent(d, -1, int(x * scale), int(y * scale), 0); xlib.XFlush(d)
    time.sleep(0.3)
    xtst.XTestFakeButtonEvent(d, 1, 1, 0); xlib.XFlush(d)
    time.sleep(0.08)
    xtst.XTestFakeButtonEvent(d, 1, 0, 0); xlib.XFlush(d)


def shot(path):
    subprocess.run(["ffmpeg", "-loglevel", "error", "-y", "-f", "x11grab", "-i", ":0", "-frames:v", "1",
                    "-vf", "scale=960:-1", path], check=True)
    print(path)


def running():
    return subprocess.run(["pgrep", "-f", "GTA5.exe"], capture_output=True).returncode == 0


def restart():
    if running() or subprocess.run(["pgrep", "-f", "PlayGTAV.exe"], capture_output=True).returncode == 0:
        subprocess.run(["pkill", "-f", "GTA5.exe"])
        for _ in range(60):
            if not running():
                break
            time.sleep(1)
        time.sleep(5)   # Proton räumt auf
    subprocess.Popen(["steam", "-applaunch", APP_ID], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                     start_new_session=True)
    print("Start über Steam angestoßen")


if __name__ == "__main__":
    cmd = sys.argv[1] if len(sys.argv) > 1 else ""
    if cmd == "shot":
        shot(sys.argv[2] if len(sys.argv) > 2 else "/tmp/gta-screen.jpg")
    elif cmd == "key":
        press(sys.argv[2:])
    elif cmd == "hold":
        press([sys.argv[2]], hold=float(sys.argv[3]))
    elif cmd == "click":
        click(float(sys.argv[2]), float(sys.argv[3]))
    elif cmd == "restart":
        restart()
    elif cmd == "running":
        print("läuft" if running() else "läuft nicht")
    else:
        print(__doc__)
