"""Test interactive iDrive controller (vmostctl inject over virtio-serial /dev/vport0p2)."""
import os
import sys
import time

sys.path.insert(0, r'd:\Projects\AI_Idrive\IDEmu')
from idemu import en1

env_dir = r'd:\Projects\AI_Idrive\entrynav1\qemu\test_run_rtx'
os.makedirs(env_dir, exist_ok=True)
rt = en1.En1Runtime(env_dir, {'id': 'en1-test', 'name': 'en1-test', 'kind': 'en1'})
rt.start()

def save(name):
    png, seq = rt.screen_png()
    out = os.path.join(r'd:\Projects\AI_Idrive\entrynav1\qemu', name)
    if png:
        open(out, 'wb').write(png)
    print(f'Saved {name} (seq={seq}, {len(png) if png else 0} bytes)', flush=True)
    return rt.frame_bytes()

def diff(a, b):
    if not a or not b:
        return -1
    _, _, _, r1 = a
    _, _, _, r2 = b
    return sum(1 for x, y in zip(r1[::19], r2[::19]) if abs(x - y) > 15)

try:
    for i in range(90):
        time.sleep(1)
        fr = rt.frame_bytes()
        if fr and max(fr[3][::97]) > 200:
            print(f'[{i}s] Main menu ready (seq={fr[0]})!', flush=True)
            break
    time.sleep(2)
    f0 = save('inp_0_before.png')
    s0 = rt.frame_seq()
    time.sleep(2)
    f_idle = rt.frame_bytes()
    print(f'Idle diff (no input): {diff(f0, f_idle)} samples', flush=True)

    print('Testing rotor(+1) ...', flush=True)
    rt.rotor(1)
    time.sleep(5)
    f1 = save('inp_1_rotor1.png')
    print(f'After rotor(+1) diff: {diff(f0, f1)} samples (seq {s0}->{rt.frame_seq()})', flush=True)

    # Check vmostd status & registered fblocks right after
    if rt._con:
        for c in (b'vmostctl --list-fblock\r\n', b'vmostctl --vmost-stat\r\n', b'cat /tmp/vmostd.log\r\n'):
            for k in range(0, len(c), 4):
                rt._con.sendall(c[k:k+4]); time.sleep(0.02)
            time.sleep(1.5)

    print('Sending rotor(+1) again ...', flush=True)
    rt.rotor(1)
    time.sleep(5)
    f2 = save('inp_2_rotor2.png')
    print(f'After rotor(+2) diff: {diff(f1, f2)} samples', flush=True)

    print('Sending key PRESS (8) ...', flush=True)
    rt.key(8, 1)
    time.sleep(0.4)
    rt.key(8, 0)
    time.sleep(6)
    f3 = save('inp_3_press.png')
    print(f'After PRESS diff: {diff(f2, f3)} samples', flush=True)

    # Also test sending RotaryEncoderConfig (0xC30) + checking console
    print('Sending RotaryEncoderConfig ACK (0xC30) + rotor(+1)...', flush=True)
    rt._send_most(0xC30, [0x01, 0x1D, 0x01, 0x00])
    time.sleep(1)
    rt.rotor(1)
    time.sleep(5)
    f4 = save('inp_4_after_c30.png')
    print(f'After C30+rotor diff: {diff(f3, f4)} samples', flush=True)

    sa, ta = rt.frame_seq(), time.time()
    time.sleep(4)
    sb, tb = rt.frame_seq(), time.time()
    print(f'FPS: {(sb-sa)/(tb-ta):.2f} ({sb-sa} frames in {tb-ta:.2f}s)', flush=True)
finally:
    rt.stop()
print('=== CONSOLE TAIL ===')
print(open(os.path.join(rt.logd, 'console.log'), 'rb').read().decode('utf-8','replace')[-2500:])
