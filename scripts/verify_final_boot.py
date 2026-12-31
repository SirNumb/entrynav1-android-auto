import json, os, socket, time, urllib.request

BASE = 'http://127.0.0.1:8765'
ART = r'C:\Users\Numb\.gemini\antigravity\brain\662581ea-78fb-40f6-9b38-f83fbaca76e3'

def req(m, p, d=None, raw=False):
    b = json.dumps(d).encode() if d is not None else None
    h = {'Content-Type': 'application/json'} if b is not None else {}
    out = urllib.request.urlopen(urllib.request.Request(BASE + p, b, h, method=m), timeout=20).read()
    return out if raw else json.loads(out.decode())

def png(name):
    b = req('GET', '/api/run/screen.png', raw=True)
    p = os.path.join(ART, name)
    open(p, 'wb').write(b)
    print(f'saved {len(b):,} B -> {name}', flush=True)

def dc(line, timeout=10):
    s = socket.create_connection(('127.0.0.1', 9001), timeout=5)
    s.settimeout(timeout)
    s.sendall((line + '\n').encode())
    o = b''
    while True:
        try:
            d = s.recv(4096)
            if not d:
                break
            o += d
            if b'[exit=' in o and o.endswith(b'\n'):
                break
        except socket.timeout:
            break
    s.close()
    return o.decode('utf-8', 'replace')

# Boot EntryNav1 (NO manual adb command - IDEmu must auto-start adb forward!)
st = req('GET', '/api/run/status')
if st.get('state') not in ('running', 'booting'):
    req('POST', '/api/env/entrynav1/start', {})
for i in range(110):
    rs = req('GET', '/api/run/status')
    if rs.get('state') == 'running':
        seq = rs.get('frame_seq')
        print(f'RUNNING seq={seq} in {i}s', flush=True)
        break
    if rs.get('state') == 'error':
        raise RuntimeError(rs.get('error'))
    time.sleep(1)

time.sleep(2.0)
png('en1_restored_1_mainmenu.png')

# Click Multimedia (slot 0)
print('Opening Multimedia...', flush=True)
req('POST', '/api/input/key', {'code': 8, 'val': 1})
time.sleep(0.12)
req('POST', '/api/input/key', {'code': 8, 'val': 0})
time.sleep(1.5)

# Click AUX front (slot 0 inside Multimedia)
print('Clicking AUX front...', flush=True)
req('POST', '/api/input/key', {'code': 8, 'val': 1})
time.sleep(0.12)
req('POST', '/api/input/key', {'code': 8, 'val': 0})
time.sleep(12.0)

png('en1_restored_2_aa_from_mm_aux.png')
print('--- en1_aa_menu.log ---', flush=True)
print(dc('RUN cat /tmp/en1_aa_menu.log').strip(), flush=True)
print('--- en1_aa.log ---', flush=True)
print(dc('RUN tail -n 25 /tmp/en1_aa.log').strip(), flush=True)
