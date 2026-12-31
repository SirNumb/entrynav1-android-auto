import json, os, socket, subprocess, time, urllib.request

ADB = r'C:\Program Files (x86)\ADB and Fastboot++\adb.exe'
BASE = 'http://127.0.0.1:8765'
ART = r'C:\Users\Numb\.gemini\antigravity\brain\662581ea-78fb-40f6-9b38-f83fbaca76e3'

def req(m, p, d=None, raw=False):
    b = json.dumps(d).encode() if d is not None else None
    h = {'Content-Type': 'application/json'} if b is not None else {}
    r = urllib.request.urlopen(urllib.request.Request(BASE + p, b, h, method=m), timeout=25)
    out = r.read()
    return out if raw else json.loads(out.decode())

# 1. Boot EntryNav1
st = req('GET', '/api/run/status')
if st.get('state') not in ('running', 'booting'):
    req('POST', '/api/env/entrynav1/start', {})
for i in range(90):
    rs = req('GET', '/api/run/status')
    if rs.get('state') == 'running':
        print(f'1. EntryNav1 running (seq={rs.get("frame_seq")}) in {i}s', flush=True)
        break
    if rs.get('state') == 'error':
        raise RuntimeError(rs.get('error'))
    time.sleep(1)

# 2. Check all 7 virtio-serial ports (including en1.aud!)
s = socket.create_connection(('127.0.0.1', 9001), timeout=5)
s.settimeout(5)
s.sendall(b'RUN grep . /sys/class/virtio-ports/*/name\n')
out = b''
while b'[exit=' not in out:
    try:
        d = s.recv(4096)
        if not d: break
        out += d
    except socket.timeout:
        break
s.close()
print('2. Guest virtio-ports:\n' + out.decode('utf-8', 'replace').strip(), flush=True)

# 3. Verify IDEmu /api/en1/aa/status + start!
print('3. AA status (before):', req('GET', '/api/en1/aa/status'), flush=True)
# Keep adb server alive while test runs (en1.aa_start also runs adb forward)
subprocess.run([ADB, 'start-server'], check=True)
res = req('POST', '/api/en1/aa/start', {})
print('4. POST /api/en1/aa/start ->', res, flush=True)
assert res.get('ok'), res

for i in range(18):
    time.sleep(1)
    if i in (5, 10, 15):
        print(f'   t={i+1}s status:', req('GET', '/api/en1/aa/status'), flush=True)
        png = req('GET', '/api/run/screen.png', raw=True)
        outp = os.path.join(ART, f'entrynav1_aa_polish_{i+1}s.png')
        open(outp, 'wb').write(png)
        print(f'   saved {len(png):,} B -> {outp}', flush=True)

# 4. Read guest /tmp/en1_aa.log (verify [AA-AUD] opened + decoded frames + clean logs!)
s = socket.create_connection(('127.0.0.1', 9001), timeout=5)
s.settimeout(5)
s.sendall(b'RUN cat /tmp/en1_aa.log\n')
out = b''
while b'[exit=' not in out:
    try:
        d = s.recv(4096)
        if not d: break
        out += d
    except socket.timeout:
        break
s.close()
print('5. Guest /tmp/en1_aa.log:\n' + out.decode('utf-8', 'replace').strip(), flush=True)

# 5. Test clean Stop via IDEmu button API!
print('6. POST /api/en1/aa/stop ->', req('POST', '/api/en1/aa/stop', {}), flush=True)
time.sleep(1.5)
print('7. AA status (after stop):', req('GET', '/api/en1/aa/status'), flush=True)
png_back = req('GET', '/api/run/screen.png', raw=True)
open(os.path.join(ART, 'entrynav1_aa_polish_return.png'), 'wb').write(png_back)
print(f'8. HMI return PNG: {len(png_back):,} B', flush=True)
