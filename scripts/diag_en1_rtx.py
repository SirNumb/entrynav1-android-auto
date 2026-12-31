"""Diagnostic boot of EntryNav1 RTX: inspect guest processes, logs, vmostctl, and glhost7."""
import os
import sys
import time

os.environ.setdefault('GLHOST7_VERBOSE', '1')
sys.path.insert(0, r'd:\Projects\AI_Idrive\IDEmu')
from idemu import en1

env_dir = r'd:\Projects\AI_Idrive\entrynav1\qemu\test_run_rtx'
os.makedirs(env_dir, exist_ok=True)

rt = en1.En1Runtime(env_dir, {'id': 'en1-test', 'name': 'en1-test', 'kind': 'en1'})
rt.start()

def send_cmd(cmd, wait=1.5):
    with rt._con_lock:
        if rt._con:
            rt._con.sendall((cmd + '\n').encode('ascii'))
    time.sleep(wait)

try:
    for i in range(45):
        time.sleep(1)
        seq = rt.frame_seq()
        if i == 15:
            print('--- Sending diagnostic commands at 15s ---', flush=True)
            send_cmd('echo "=== PS ==="; ps w | grep -E "Hmi|vmost|Xvfb|dlt|en1"; echo "=== HMI LOG ==="; cat /tmp/hmi.log; echo "=== XVFB LOG ==="; cat /tmp/xvfb.log; echo "=== VMOSTD LOG ==="; cat /tmp/vmostd_out.log; echo "=== VMOSTCTL ==="; vmostctl --help 2>&1; vmostctl list-fblock 2>&1', 2.0)
        if i == 25:
            send_cmd('echo "=== DLT CAPTURE ==="; dlt-receive -o /tmp/raw.dlt 127.0.0.1 & DP=$!; sleep 2; kill $DP 2>/dev/null; sleep 0.5; strings /tmp/raw.dlt | grep -iE "gl|egl|ilm|wal|err|fail|vmost|hmi|surface|swap|shader|program" | tail -n 80', 4.0)
        if i == 35:
            send_cmd('echo "=== PS2 ==="; ps w | grep -E "Hmi|vmost|Xvfb"; echo "=== HMI LOG2 ==="; cat /tmp/hmi.log; echo "=== TTY CHECK ==="; stty -F /dev/ttyS0 -a 2>&1; stty -F /dev/ttyS1 -a 2>&1; echo "=== VMOST FBLOCKS ==="; vmostctl list-fblock 2>&1; echo "=== END ==="', 2.0)
        if seq > 0:
            print(f'[{i}s] GOT FRAME seq={seq}!', flush=True)
finally:
    rt.stop()

for fn in ('renderer.log', 'qemu.log', 'console.log'):
    p = os.path.join(rt.logd, fn)
    if os.path.exists(p):
        txt = open(p, 'rb').read().decode('utf-8', 'replace')
        print(f'=== {fn} ({len(txt)} chars) ===')
        print(txt)
