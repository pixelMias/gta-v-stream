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
import ctypes, os, subprocess, sys, time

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


def window_geometry():
    """x, y, width, height of the GTA window content. xwininfo, not wmctrl: wmctrl's y is off by the title bar."""
    out = subprocess.run(["xwininfo", "-name", WINDOW], capture_output=True, text=True).stdout
    vals = {}
    for line in out.splitlines():
        line = line.strip()
        for key in ("Absolute upper-left X", "Absolute upper-left Y", "Width", "Height"):
            if line.startswith(key + ":"):
                vals[key] = int(line.split(":")[1])
    if len(vals) < 4:
        return None
    x, y, w, h = vals["Absolute upper-left X"], vals["Absolute upper-left Y"], vals["Width"], vals["Height"]
    # Fullscreen (Alt+Enter, Matthias 1.12.) on the 16:10 screen: GTA draws 16:9 with black bars above and below.
    # Return the picture itself, so every relative position (phone buttons, subtitles, menus) still fits.
    if x == 0 and y == 0 and w / h < 1.7:
        ch = round(w * 9 / 16)
        y, h = (h - ch) // 2, ch
    return x, y, w, h


def screen_colours():
    """Share of near-black, red and yellow pixels in the GTA window (scaled to 160x100)."""
    geo = window_geometry()
    if not geo:
        return 0, 0, 0
    x, y, w, h = geo
    raw = subprocess.run(["ffmpeg", "-loglevel", "error", "-f", "x11grab", "-video_size", f"{w}x{h}", "-i", f":0+{x},{y}",
                          "-frames:v", "1", "-vf", "scale=160:100", "-f", "rawvideo", "-pix_fmt", "rgb24", "-"],
                         capture_output=True).stdout
    total = 160 * 100
    if len(raw) < total * 3:
        return 0, 0, 0
    dark = red = yellow = 0
    for i in range(0, len(raw), 3):
        r, g, b = raw[i], raw[i + 1], raw[i + 2]
        if r < 25 and g < 25 and b < 25:
            dark += 1
        elif r > 120 and g < 60 and b < 60:
            red += 1
        elif r > 180 and g > 140 and b < 80:
            yellow += 1
    return dark / total, red / total, yellow / total


def subtitle_crop(path):
    """Saves the subtitle strip (bottom centre of the GTA window) as JPEG if it shows text that changed since the
    last call. Exit code 0 = new subtitle in path, 1 = nothing new. Text = many near-white pixels in the strip."""
    geo = window_geometry()
    if not geo:
        return False
    x, y, w, h = geo
    cx, cy, cw, ch = x + int(w * 0.12), y + int(h * 0.82), int(w * 0.76), int(h * 0.13)
    raw = subprocess.run(["ffmpeg", "-loglevel", "error", "-f", "x11grab", "-video_size", f"{cw}x{ch}", "-i", f":0+{cx},{cy}",
                          "-frames:v", "1", "-vf", "scale=190:32", "-f", "rawvideo", "-pix_fmt", "gray", "-"],
                         capture_output=True).stdout
    if len(raw) < 190 * 32:
        return False
    white = [1 if v > 225 else 0 for v in raw]
    if sum(white) < 40:   # no text in the strip
        return False
    sig = "".join(str(v) for v in white)
    state = "/tmp/gtactl-subtitle.sig"
    try:
        old = open(state).read()
    except OSError:
        old = ""
    same = sum(a != b for a, b in zip(sig, old)) < 60 if len(old) == len(sig) else False
    if same:
        return False
    open(state, "w").write(sig)
    subprocess.run(["ffmpeg", "-loglevel", "error", "-y", "-f", "x11grab", "-video_size", f"{cw}x{ch}", "-i", f":0+{cx},{cy}",
                    "-frames:v", "1", path], check=False)
    return True


def crop(fx, fy, fw, fh, path):
    """JPEG of a part of the GTA window, given as fractions of its size (0..1)."""
    geo = window_geometry()
    if not geo:
        return False
    x, y, w, h = geo
    cx, cy, cw, ch = x + int(w * fx), y + int(h * fy), max(16, int(w * fw)), max(16, int(h * fh))
    r = subprocess.run(["ffmpeg", "-loglevel", "error", "-y", "-f", "x11grab", "-video_size", f"{cw}x{ch}",
                        "-i", f":0+{cx},{cy}", "-frames:v", "1", path])
    return r.returncode == 0


def _pixels(fx, fy, fw, fh):
    geo = window_geometry()
    if not geo:
        return b""
    x, y, w, h = geo
    cx, cy, cw, ch = x + int(w * fx), y + int(h * fy), max(4, int(w * fw)), max(4, int(h * fh))
    return subprocess.run(["ffmpeg", "-loglevel", "error", "-f", "x11grab", "-video_size", f"{cw}x{ch}", "-i", f":0+{cx},{cy}",
                           "-frames:v", "1", "-f", "rawvideo", "-pix_fmt", "rgb24", "-"], capture_output=True).stdout


def incoming_call():
    """True while the phone shows an incoming call: green accept and red decline button bottom right (Matthias
    30.11.: visible ~10 s, then ~15 s gone, Enter takes the call)."""
    g = _pixels(0.88, 0.925, 0.04, 0.05)
    r = _pixels(0.93, 0.925, 0.04, 0.05)
    green = sum(1 for i in range(0, len(g) - 2, 3) if g[i + 1] > 150 and g[i] < 120 and g[i + 2] < 120)
    red = sum(1 for i in range(0, len(r) - 2, 3) if r[i] > 150 and r[i + 1] < 90 and r[i + 2] < 90)
    return green > 10 and red > 10


def savescreen():
    """True for the yellow "achtung" question whether to overwrite the autosave slot (black with yellow title)."""
    dark, _, yellow = screen_colours()
    return dark > 0.75 and yellow > 0.004


def failscreen():
    """True if GTA shows "Mission fehlgeschlagen": almost all black, with a band of red letters in the middle."""
    geo = window_geometry()
    if not geo:
        return False
    x, y, w, h = geo
    raw = subprocess.run(["ffmpeg", "-loglevel", "error", "-f", "x11grab", "-video_size", f"{w}x{h}", "-i", f":0+{x},{y}",
                          "-frames:v", "1", "-vf", "scale=160:100", "-f", "rawvideo", "-pix_fmt", "rgb24", "-"],
                         capture_output=True).stdout
    if len(raw) < 160 * 100 * 3:
        return False
    dark = red = 0
    for i in range(0, len(raw), 3):
        r, g, b = raw[i], raw[i + 1], raw[i + 2]
        if r < 25 and g < 25 and b < 25:
            dark += 1
        elif r > 120 and g < 60 and b < 60:
            red += 1
    total = 160 * 100
    return dark > 0.80 * total and red > 0.005 * total


def running():
    return subprocess.run(["pgrep", "-f", "GTA5.exe"], capture_output=True).returncode == 0


def launch_chain_alive():
    """Anything of the last start still around (Steam reaper, Proton, wineserver of the GTA prefix)?"""
    return subprocess.run(["pgrep", "-f", "AppId=271590|PlayGTAV.exe|GTA5.exe"], capture_output=True).returncode == 0


def dismiss_error_dialog(timeout=90):
    """Rockstar's launcher sometimes says 'Das Spiel konnte nicht gestartet werden' right after a start; OK helps."""
    end = time.time() + timeout
    while time.time() < end:
        windows = subprocess.run(["wmctrl", "-l"], capture_output=True, text=True).stdout
        if any(line.rstrip().endswith(" Fehler") or line.rstrip().endswith(" Error") for line in windows.splitlines()):
            for title in ("Fehler", "Error"):
                subprocess.run(["wmctrl", "-a", title], check=False)
            time.sleep(0.5)
            xlib, xtst, d = x11()
            code = xlib.XKeysymToKeycode(d, xlib.XStringToKeysym(b"Return"))
            xtst.XTestFakeKeyEvent(d, code, 1, 0); xlib.XFlush(d); time.sleep(0.08)
            xtst.XTestFakeKeyEvent(d, code, 0, 0); xlib.XFlush(d)
            print("Fehlerdialog mit OK geschlossen")
            return True
        if running():
            return False
        time.sleep(2)
    return False


MODLOG = os.path.expanduser("~/.local/share/Steam/steamapps/common/Grand Theft Auto V/GtaStream.log")


def story(timeout=300):
    """Gets from the launcher menu into story mode: clicks STORY-MODUS until the mod reports its script started."""
    start = time.time()
    while time.time() - start < timeout:
        try:
            if os.path.getmtime(MODLOG) > start and "Skript gestartet" in open(MODLOG, encoding="utf-8", errors="replace").read():
                print("Story-Modus läuft")
                return True
        except OSError:
            pass
        geo = window_geometry()
        if geo and time.time() - start > 60:
            x, y, w, h = geo
            xlib, _, d = x11()
            xlib.XDefaultScreen.argtypes = [ctypes.c_void_p]
            xlib.XDisplayWidth.argtypes = [ctypes.c_void_p, ctypes.c_int]
            sx = 960 / xlib.XDisplayWidth(d, xlib.XDefaultScreen(d))   # click() takes screenshot coordinates
            click((x + 0.93 * w) * sx, (y + 0.95 * h) * sx)   # bottom right: STORY-MODUS
            print("STORY-MODUS geklickt")
            time.sleep(20)
            continue
        time.sleep(5)
    print("Story-Modus nicht erreicht")
    return False


USER_REG = os.path.expanduser("~/.local/share/Steam/steamapps/compatdata/271590/pfx/user.reg")


def free_mouse():
    """Wine setting for the GTA prefix (only while GTA is closed, Wine rewrites the file on exit): do not grab the
    pointer, so the mouse can leave the GTA window. Backup next to it: user.reg.gtastream-backup."""
    try:
        text = open(USER_REG, encoding="utf-8", errors="replace").read()
    except OSError:
        return
    if "[Software\\\\Wine\\\\X11 Driver]" in text and '"GrabPointer"="N"' in text:
        return
    backup = USER_REG + ".gtastream-backup"
    if not os.path.exists(backup):
        open(backup, "w", encoding="utf-8").write(text)
    stamp = int(time.time())
    block = f'\n[Software\\\\Wine\\\\X11 Driver] {stamp}\n"GrabFullscreen"="N"\n"GrabPointer"="N"\n'
    open(USER_REG, "a", encoding="utf-8").write(block)
    print("Wine: Maus wird nicht mehr im GTA-Fenster gefangen")


def restart():
    if running() or launch_chain_alive():
        subprocess.run(["pkill", "-f", "GTA5.exe"])
        # Wait until the whole launch chain is gone; starting again too early gives the "reinstall" error.
        for _ in range(90):
            if not launch_chain_alive():
                break
            time.sleep(1)
        else:
            subprocess.run(["pkill", "-f", "PlayGTAV.exe"])
            time.sleep(5)
        time.sleep(3)
    free_mouse()
    for attempt in range(3):
        subprocess.Popen(["steam", "-applaunch", APP_ID], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                         start_new_session=True)
        print("Start über Steam angestoßen")
        if not dismiss_error_dialog():
            story()
            return
        # OK ends this start attempt: wait until it is gone, then try again.
        for _ in range(60):
            if not launch_chain_alive():
                break
            time.sleep(1)
        time.sleep(5)
    print("GTA ließ sich dreimal nicht starten")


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
    elif cmd == "failscreen":
        hit = failscreen()
        print("Mission fehlgeschlagen" if hit else "kein Fehlschlag")
        sys.exit(0 if hit else 1)
    elif cmd == "story":
        story()
    elif cmd == "incomingcall":
        hit = incoming_call()
        print("Anruf" if hit else "kein Anruf")
        sys.exit(0 if hit else 1)
    elif cmd == "crop":
        ok = crop(float(sys.argv[2]), float(sys.argv[3]), float(sys.argv[4]), float(sys.argv[5]), sys.argv[6])
        sys.exit(0 if ok else 1)
    elif cmd == "subtitle":
        sys.exit(0 if subtitle_crop(sys.argv[2] if len(sys.argv) > 2 else "/tmp/gta-subtitle.jpg") else 1)
    elif cmd == "savescreen":
        hit = savescreen()
        print("Speicherfrage" if hit else "keine Speicherfrage")
        sys.exit(0 if hit else 1)
    elif cmd == "dismiss":
        dismiss_error_dialog(5)
    elif cmd == "running":
        print("läuft" if running() else "läuft nicht")
    else:
        print(__doc__)
