"""key.py KEY[,KEY...] [hold_s] -- send scan-coded key presses to the foreground window.
A key may carry modifiers: ctrl+up, alt+down, shift+f5."""
import ctypes, sys, time
from ctypes import wintypes
u = ctypes.WinDLL("user32", use_last_error=True)
VK = {"enter": (0x0D, 0x1C), "esc": (0x1B, 0x01), "up": (0x26, 0x48, 1), "down": (0x28, 0x50, 1),
      "left": (0x25, 0x4B, 1), "right": (0x27, 0x4D, 1), "space": (0x20, 0x39), "f": (0x46, 0x21),
      "x": (0x58, 0x2D), "y": (0x59, 0x15), "a": (0x41, 0x1E), "d": (0x44, 0x20), "w": (0x57, 0x11),
      "s": (0x53, 0x1F), "c": (0x43, 0x2E), "v": (0x56, 0x2F), "tab": (0x09, 0x0F), "q": (0x51, 0x10),
      "e": (0x45, 0x12), "r": (0x52, 0x13), "f4": (0x73, 0x3E), "f5": (0x74, 0x3F), "f6": (0x75, 0x40), "f7": (0x76, 0x41), "f8": (0x77, 0x42),
      "f9": (0x78, 0x43), "f10": (0x79, 0x44), "f11": (0x7A, 0x57), "f12": (0x7B, 0x58), "backspace": (0x08, 0x0E), "pgup": (0x21, 0x49, 1),
      "pgdn": (0x22, 0x51, 1), "home": (0x24, 0x47, 1), "end": (0x23, 0x4F, 1), "1": (0x31, 0x02),
      "2": (0x32, 0x03), "3": (0x33, 0x04), "4": (0x34, 0x05), "5": (0x35, 0x06), "]": (0xDD, 0x1B), "[": (0xDB, 0x1A)}
MOD = {"ctrl": (0x11, 0x1D), "alt": (0x12, 0x38), "shift": (0x10, 0x2A)}
def press(name, hold):
    *mods, name = name.split("+")
    for m in mods: u.keybd_event(MOD[m][0], MOD[m][1], 0, 0)
    e = VK[name]; vk, sc = e[0], e[1]; ext = 1 if len(e) > 2 else 0
    u.keybd_event(vk, sc, ext, 0); time.sleep(hold); u.keybd_event(vk, sc, ext | 2, 0)
    for m in reversed(mods): u.keybd_event(MOD[m][0], MOD[m][1], 2, 0)
def game_in_front():
    # Refuse to type into anything but the game (keys once went to the user's window).
    h = u.GetForegroundWindow(); pid = wintypes.DWORD()
    u.GetWindowThreadProcessId(h, ctypes.byref(pid))
    k = ctypes.WinDLL("kernel32"); q = k.OpenProcess(0x1000, False, pid.value)
    buf = ctypes.create_unicode_buffer(520); n = wintypes.DWORD(520)
    ok = q and k.QueryFullProcessImageNameW(q, 0, buf, ctypes.byref(n))
    if q: k.CloseHandle(q)
    return bool(ok) and buf.value.lower().endswith(("forza_steamworks_release_final.exe",
                                                    "forza_gaming.desktop.x64_release_final.exe"))
hold = float(sys.argv[2]) if len(sys.argv) > 2 else 0.3
for k in sys.argv[1].split(","):
    if not game_in_front():
        import subprocess
        import os
        subprocess.run([sys.executable, "C:/Users/tj/.claude/skills/vr-mod/scripts/vrmod.py",
                        "--profile", os.environ.get("FMVR_PROFILE", "vrmod.json"), "game", "focus"],
                       cwd="D:/Modding/ForzaMotorSportVR", capture_output=True)
        time.sleep(0.5)
    if not game_in_front():
        sys.exit("key.py: the game is not the foreground window; keys not sent")
    press(k.strip().lower(), hold); time.sleep(0.9)
