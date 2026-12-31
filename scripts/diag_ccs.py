"""Capture HmiMain3D DLT logs while sending 0xE5.01 ZBE commands."""
import os
import sys
import time

sys.path.insert(0, r'd:\Projects\AI_Idrive\IDEmu')
from idemu import en1

rt = en1.En1Runtime(r'd:\Projects\AI_Idrive\entrynav1\qemu\test_run_rtx', {'id': 'en1-test', 'name': 'en1-test', 'kind': 'en1'})
rt.start()

def send_slow(c, w=1.0):
    d = (c + '\r\n').encode('ascii')
    for k in range(0, len(d), 4):
        if rt._con:
            rt._con.sendall(d[k:k+4])
        time.sleep(0.02)
    time.sleep(w)

try:
    for i in range(55):
        time.sleep(1)
        fr = rt.frame_bytes()
        if fr and max(fr[3][::97]) > 200:
            print(f'[{i}s] Main menu ready', flush=True)
            break
    time.sleep(1)
    # Start DLT capture!
    send_slow('vmostctl --list-fblock', 1.5)
    send_slow('dlt-receive -o /tmp/ccs.dlt 127.0.0.1 &', 0.5)
    time.sleep(1)
    # Test rotor + TILT DOWN (10) + PRESS (8) + RADIO (5) + MENU (1)
    rt.rotor(3); time.sleep(1.5)
    rt.key(10, 1); time.sleep(0.3); rt.key(10, 0); time.sleep(1.0)
    rt.key(5, 1); time.sleep(0.3); rt.key(5, 0); time.sleep(1.0)
    rt.key(8, 1); time.sleep(0.3); rt.key(8, 0); time.sleep(1.0)
    rt.key(1, 1); time.sleep(0.3); rt.key(1, 0); time.sleep(1.5)
    send_slow('kill $!', 0.5)
    send_slow('strings /tmp/boot.dlt | grep -n -C 5 -iE "IgnitionKey|E5.01 -> active|E2.01|E4.01|EB.01|BE.01|starting CCS|started CCS|onCentralControl|onPowerModeChanged" | head -n 90', 4.0)
    send_slow('cat /tmp/hmi.log | head -n 40', 1.5)
    send_slow('strings /tmp/boot.dlt | grep -iE "FBlock .*-> active" | head -n 40', 2.0)
finally:
    rt.stop()

print(open(os.path.join(rt.logd, 'console.log'), 'rb').read().decode('utf-8', 'replace')[-6000:])
