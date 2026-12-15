import os, sys, time
sys.path.insert(0, r'D:\Modding\vr-mod\scripts')
os.environ.setdefault('VRMOD_PROFILE', 'D:/Modding/ForzaMotorSportVR/vrmod.json')
from camfind import game
from PIL import Image
G = r'Z:\SteamLibrary\steamapps\common\Forza Motorsport'
OUT = os.path.join(G, 'fmvr_hunt.out')
def lines():
    try:
        with open(OUT) as f: return f.read().splitlines()
    except OSError: return []
def run(cmd, grab_after=None):
    n = len(lines())
    with open(os.path.join(G, 'fmvr_hunt.cmd'), 'w') as f: f.write(cmd + '\n')
    shot = None
    if grab_after is not None:
        time.sleep(grab_after); shot = game.grab()
    for _ in range(600):
        new = lines()[n:]
        if any(l.startswith('done') for l in new): return new, shot
        time.sleep(0.25)
    return lines()[n:], shot
game.focus(); time.sleep(0.5)
value = sys.argv[1]
ranges = [r.split('-') for r in sys.argv[2:]]
base = game.grab(); time.sleep(0.4); base2 = game.grab()
print('noise', round(game.image_diff(base, base2), 2))
for a, b in ranges:
    out, shot = run(f'poke {value} 2500 {a} {b}', grab_after=1.6)
    after = game.grab()
    print(f'[{a}..{b}]', 'poked', round(game.image_diff(base, shot), 2), 'after', round(game.image_diff(base, after), 2), '|', out[0] if out else '')
    shot.resize((640, 360)).save(rf'build\camfind\shots\poke_{a}_{b}.png')
