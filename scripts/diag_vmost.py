"""Inspect live vmostd apps, fblocks, own-addr, and DLT VMOST/CCS logs."""
import os
import sys
import time

sys.path.insert(0, r'd:\Projects\AI_Idrive\IDEmu')
from idemu import en1

rt = en1.En1Runtime(r'd:\Projects\AI_Idrive\entrynav1\qemu\test_run_rtx', {'id': 'en1-test', 'name': 'en1-test', 'kind': 'en1'})
rt.start()

def send_slow(line, wait=1.5):
    data = (line + '\r\n').encode('ascii')
    for i in range(0, len(data), 4):
        if rt._con:
            rt._con.sendall(data[i:i+4])
        time.sleep(0.02)
    time.sleep(wait)

try:
    for i in range(50):
        time.sleep(1)
        if rt.frame_seq() >= 2:
            break
    time.sleep(1)
    for cmd, w in [
        ('vmostctl --own-addr', 1.5),
        ('vmostctl --apps', 1.5),
        ('vmostctl --list-fblock', 1.5),
        ('vmostctl --vmost-stat', 1.5),
        ('dlt-receive -o /tmp/r.dlt 127.0.0.1 &', 0.5),
        ('sleep 2; kill $!', 3.0),
        ('strings /tmp/r.dlt | grep -iE "vmost|ccs|zbe|rotary|pushbut|0xe5|central|fblock|shadow|registry|mainmenu|hmi" | tail -n 50', 3.0),
        ('tail -n 30 /tmp/vmostd.log', 1.5),
    ]:
        send_slow(cmd, w)
finally:
    rt.stop()

print(open(os.path.join(rt.logd, 'console.log'), 'rb').read().decode('utf-8', 'replace')[-6000:])
