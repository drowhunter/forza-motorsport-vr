import ctypes,time
u=ctypes.WinDLL("user32")
def k(vk,sc,n,gap=0.3):
    for i in range(n):
        u.keybd_event(vk,sc,1,0); time.sleep(0.15); u.keybd_event(vk,sc,3,0); time.sleep(gap)
RIGHT=(0x27,0x4D); LEFT=(0x25,0x4B); DOWN=(0x28,0x50)
k(*RIGHT,1); time.sleep(1.0)          # Timed Race
for i in range(5): k(*DOWN,1,0.8)      # to Race timer
k(*RIGHT,30)                           # long timer
time.sleep(0.6); k(*DOWN,1,0.8)        # Drivatars
k(*LEFT,25)                            # 0
