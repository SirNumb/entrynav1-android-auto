"""Find the exact 0xD1.02.0x430 (ESimplePowerMode) value that sets alive=1 and starts CHmiCCSController!"""
import os
import sys
import time

sys.path.insert(0, r'd:\Projects\AI_Idrive\IDEmu')
from idemu import en1

rt = en1.En1Runtime(r'd:\Projects\AI_Idrive\entrynav1\qemu\test_run_rtx', {'id': 'en1-test', 'name': 'en1-test', 'kind': 'en1'})
rt.start()

def diff(a, b):
    if not a or not b:
        return -1
    return sum(1 for x, y in zip(a[3][::19], b[3][::19]) if abs(x - y) > 15)

def send_slow(c, w=1.0):
    d = (c + '\r\n').encode('ascii')
    for k in range(0, len(d), 4):
        if rt._con:
            rt._con.sendall(d[k:k+4])
        time.sleep(0.02)
    time.sleep(w)

try:
    # Wait for HmiMain3D to boot up and register shadows (~28s)
    time.sleep(30)
    send_slow('dlt-receive -o /tmp/pm.dlt 127.0.0.1 &', 0.5)

    # First set valid 0xD1.02.0x432 (0x01) and 0xD1.02.0xC10 (4 bytes matching TX 00080008)
    rt._send_most(0x432, [0x01], fblock=0xD1, inst=0x02, op=0x0C, dev=0x0102)
    rt._send_most(0xC10, [0x00, 0x08, 0x00, 0x08], fblock=0xD1, inst=0x02, op=0x0C, dev=0x0102)
    time.sleep(0.5)

    # Sweep 0xD1.02.0x430 = 0x00..0x0F and 2-byte variants
    for val in range(0x00, 0x10):
        rt._send_most(0x430, [val], fblock=0xD1, inst=0x02, op=0x0C, dev=0x0102)
        time.sleep(0.8)
        s = rt.frame_seq()
        if s >= 1:
            print(f'*** [430={val:#04x}] FRAME SEQ = {s} ***', flush=True)
            break
    else:
        # Also try 0x432=0x00 with 0x430=0x00..0x08
        rt._send_most(0x432, [0x00], fblock=0xD1, inst=0x02, op=0x0C, dev=0x0102)
        for val in (0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x08, 0x0A, 0x0F, 0x10, 0x20, 0x40, 0x80):
            rt._send_most(0x430, [val], fblock=0xD1, inst=0x02, op=0x0C, dev=0x0102)
            time.sleep(0.6)
            if rt.frame_seq() >= 1:
                print(f'*** [432=0,430={val:#04x}] FRAME SEQ = {rt.frame_seq()} ***', flush=True)
                break

    # Check if frames are running and test rotor!
    f0 = rt.frame_bytes()
    s0 = rt.frame_seq()
    print(f'After sweep: seq={s0}', flush=True)
    if f0:
        png, _ = rt.screen_png()
        if png:
            open(r'd:\Projects\AI_Idrive\entrynav1\qemu\pm_before.png', 'wb').write(png)
    rt.rotor(1); time.sleep(3)
    f1 = rt.frame_bytes()
    s1 = rt.frame_seq()
    print(f'After rotor(+1): seq {s0}->{s1} diff={diff(f0, f1)}', flush=True)
    if f1:
        png, _ = rt.screen_png()
        if png:
            open(r'd:\Projects\AI_Idrive\entrynav1\qemu\pm_after_rotor.png', 'wb').write(png)

    send_slow('kill $!', 0.5)
    send_slow('strings /tmp/pm.dlt | grep -iE "ESimplePowerMode|Cannot set config|Set both rotary|Set button|started CCS|starting CCS|PowerState:|onCCSRotary|onCCSPush|SVC_.*D1|D1\\.02|EB\\.0|invalid.*D1" | head -n 80', 3.5)
finally:
    rt.stop()
print('=== CONSOLE TAIL ===')
print(open(os.path.join(rt.logd, 'console.log'), 'rb').read().decode('utf-8','replace')[-5000:])
