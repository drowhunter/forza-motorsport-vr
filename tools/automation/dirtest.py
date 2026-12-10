import ctypes, sys, time
sys.path.insert(0, r"D:\Modding\vr-mod\scripts")
from camfind import game
u = ctypes.WinDLL("user32")
INS = (0x2D, 0x52, 1)
KEYS = {"F1": (0x70, 0x3B, 0), "F2": (0x71, 0x3C, 0), "F3": (0x72, 0x3D, 0)}
def down(k): u.keybd_event(k[0], k[1], k[2], 0)
def up(k): u.keybd_event(k[0], k[1], k[2] | 2, 0)
def tap(k): down(k); time.sleep(0.2); up(k); time.sleep(0.6)
out = r"D:\Modding\ForzaMotorSportVR\build\camfind\shots"
game.focus(); time.sleep(0.5)
base = game.grab(); base.save(out + r"\dir_base.png")
taps = int(sys.argv[1]) if len(sys.argv) > 1 else 1   # Insert presses to reach the slot
for _ in range(taps): tap(INS)
for name, k in KEYS.items():
    down(k); time.sleep(0.6); img = game.grab(); up(k); time.sleep(0.6)
    img.save(out + rf"\dir_{name}.png")
    print(name, round(game.image_diff(base, img), 2))
for _ in range(4 - taps): tap(INS)    # back to 0
print("released", round(game.image_diff(base, game.grab()), 2))
