"""Live end-to-end Android Auto test:
  Galaxy Z Flip5 (Android Auto 18.2 Headunit Server :5277)
    -> adb forward tcp:5277 tcp:5277
    -> IDEmu en1.aa relay <-> /dev/vport0p6
    -> native HU_ENTRYNAV en1_aa (mbedTLS 3.6.3 + micro_aap + OpenH264 v2.5.0 + GLESv2 YUV shader + real ILM + vmostd)
    -> RTX 4060 display inside EntryNav1!
"""
import json
import os
import socket
import subprocess
import sys
import threading
import time
import urllib.request

ADB = r'C:\Program Files (x86)\ADB and Fastboot++\adb.exe'
BASE = 'http://127.0.0.1:8765'
AA_BIN = r'd:\Projects\AI_Idrive\entrynav1\aa\en1_aa'
OUT = r'd:\Projects\AI_Idrive\entrynav1\qemu'

def req(method, path, data=None, raw=False, timeout=15):
    body = json.dumps(data).encode('utf-8') if data is not None else None
    headers = {'Content-Type': 'application/json'} if body is not None else {}
    r = urllib.request.Request(BASE + path, data=body, headers=headers, method=method)
    with urllib.request.urlopen(r, timeout=timeout) as resp:
        b = resp.read()
        return (resp.status, dict(resp.headers), b) if raw else (resp.status, dict(resp.headers), json.loads(b.decode('utf-8')))

def dev_cmd(line, payload=b'', stream=False, timeout=60):
    s = socket.create_connection(('127.0.0.1', 9001), timeout=10)
    s.settimeout(timeout)
    s.sendall((line + '\n').encode('utf-8'))
    if payload:
        s.sendall(payload)
    acc = ''
    done_tok = 'PONG\n' if line == 'PING' else ('\n' if line.startswith('PUT ') else '[exit=')
    while True:
        try:
            d = s.recv(4096)
        except socket.timeout:
            break
        if not d:
            break
        txt = d.decode('utf-8', 'replace')
        acc += txt
        if stream:
            sys.stdout.write(txt); sys.stdout.flush()
        if done_tok in acc and acc.endswith('\n'):
            break
    s.close()
    return acc

# 1. Start ADB server & forward 5277 (and keep adb daemon alive!)
print('1. Setting up ADB forward tcp:5277 -> tcp:5277 ...', flush=True)
subprocess.run([ADB, 'start-server'], check=True)
subprocess.run([ADB, 'forward', 'tcp:5277', 'tcp:5277'], check=True)
chk = subprocess.run([ADB, 'shell', 'ss -ltn 2>/dev/null || netstat -ltn 2>/dev/null'], capture_output=True, text=True)
if '5277' not in chk.stdout:
    print('   WARN: 5277 not visible in ss/netstat (may still be bound IPv6/unix; proceeding)', flush=True)
else:
    print('   Phone Headunit Server CONFIRMED listening on :5277!', flush=True)

# 2. Ensure EntryNav1 is running in IDEmu
_, _, st = req('GET', '/api/run/status')
if st.get('state') not in ('running', 'booting'):
    print('2. Starting EntryNav1 via IDEmu ...', flush=True)
    req('POST', '/api/env/entrynav1/start', {})
else:
    print(f"2. EntryNav1 already {st.get('state')}", flush=True)

for i in range(90):
    _, _, rs = req('GET', '/api/run/status')
    if rs.get('state') == 'running':
        print(f"   EntryNav1 running (seq={rs.get('frame_seq')})", flush=True)
        break
    if rs.get('state') == 'error':
        raise RuntimeError(rs.get('error'))
    time.sleep(1)
else:
    raise RuntimeError('EntryNav1 boot timeout')

_, _, p0 = req('GET', '/api/run/screen.png', raw=True)
open(os.path.join(OUT, 'aa_live_0_hmi.png'), 'wb').write(p0)
print(f'3. Saved HMI baseline: {len(p0):,} B', flush=True)

# 3. Push en1_aa over en1_devd (no rootfs rebuild!)
data = open(AA_BIN, 'rb').read()
t0 = time.time()
resp = dev_cmd(f'PUT /tmp/en1_aa {len(data)}', payload=data).strip()
print(f'4. Pushed en1_aa ({len(data):,} B) in {(time.time()-t0)*1000:.0f} ms -> {resp}', flush=True)
assert resp.startswith('OK '), resp

# 4. Run en1_aa live against phone :5277 via en1.aa relay!
print('5. Launching en1_aa inside EntryNav1 (35s live test) ...', flush=True)
thr = threading.Thread(
    target=lambda: dev_cmd('RUN . /etc/en1_dev_env; EN1_AA_DUMP_H264=/tmp/aa.h264 exec /tmp/en1_aa --dev "$EN1_AA_DEV" --seconds 35', stream=True, timeout=55),
    daemon=True,
)
thr.start()

for idx, wait in enumerate((7, 7, 7, 7), 1):
    time.sleep(wait)
    _, _, px = req('GET', '/api/run/screen.png', raw=True)
    outp = os.path.join(OUT, f'aa_live_{idx}.png')
    open(outp, 'wb').write(px)
    print(f'   [shot {idx}] {len(px):,} B -> {outp}', flush=True)
    if idx == 3:
        print('   Sending iDrive rotor(+1) ...', flush=True)
        req('POST', '/api/input/rotor', {'delta': 1})

thr.join(timeout=20)
print('6. Checking /tmp/aa.h264 dump size inside guest ...', flush=True)
dev_cmd('RUN ls -la /tmp/aa.h264 2>&1 || true', stream=True, timeout=10)
print('DONE!', flush=True)
