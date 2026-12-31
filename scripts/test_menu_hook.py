import json, os, socket, subprocess, time, urllib.request

ADB = r'C:\Program Files (x86)\ADB and Fastboot++\adb.exe'
BASE = 'http://127.0.0.1:8765'
ART = r'C:\Users\Numb\.gemini\antigravity\brain\662581ea-78fb-40f6-9b38-f83fbaca76e3'

def req(m, p, d=None, raw=False):
    b = json.dumps(d).encode() if d is not None else None
    h = {'Content-Type': 'application/json'} if b is not None else {}
    out = urllib.request.urlopen(urllib.request.Request(BASE + p, b, h, method=m), timeout=15).read()
    return out if raw else json.loads(out.decode())

def png(name):
    b = req('GET', '/api/run/screen.png', raw=True)
    p = os.path.join(ART, name)
    open(p, 'wb').write(b)
    print(f'  saved {len(b):,} B -> {p}', flush=True)

def dc(line, payload=b'', timeout=12):
    s = socket.create_connection(('127.0.0.1', 9001), timeout=5); s.settimeout(timeout)
    s.sendall((line + '\n').encode())
    if payload: s.sendall(payload)
    o = b''
    done = b'\n' if line.startswith('PUT ') else b'[exit='
    while True:
        try:
            d = s.recv(4096)
            if not d: break
            o += d
            if done in o and o.endswith(b'\n'): break
        except socket.timeout: break
    s.close()
    return o.decode('utf-8', 'replace')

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

# 2. Start adb forward (keep adb daemon alive!)
subprocess.run([ADB, 'start-server'], check=True)
subprocess.run([ADB, 'forward', 'tcp:5277', 'tcp:5277'], check=True)

# 3. Push en1_aa + en1_aa_menu and start en1_aa_menu daemon
for src, dst in ((r'd:\Projects\AI_Idrive\entrynav1\aa\en1_aa', '/tmp/en1_aa'),
                 (r'd:\Projects\AI_Idrive\entrynav1\aa\en1_aa_menu', '/tmp/en1_aa_menu')):
    data = open(src, 'rb').read()
    print(f'PUSH {dst} ({len(data):,} B):', dc(f'PUT {dst} {len(data)}', data).strip(), flush=True)

print('START en1_aa_menu:', dc('RUN . /etc/en1_dev_env; /tmp/en1_aa_menu --daemon /tmp/en1_aa_menu.pid /tmp/en1_aa_menu.log; sleep 0.5; cat /tmp/en1_aa_menu.log').strip(), flush=True)

# 4. Scroll from Multimedia (slot 0) -> BMW Services (slot 2) -> screenshot -> PRESS!
time.sleep(1.5)
req('POST', '/api/input/rotor', {'delta': 2})
time.sleep(1.5)
png('entrynav1_menu_hook_1_bmw.png')
print('PRESSING BMW Services (iDrive click!) ...', flush=True)
req('POST', '/api/input/key', {'code': 8, 'val': 1}); time.sleep(0.12); req('POST', '/api/input/key', {'code': 8, 'val': 0})
time.sleep(10.0)
png('entrynav1_menu_hook_2_aa.png')
print('en1_aa_menu.log:\n' + dc('RUN cat /tmp/en1_aa_menu.log').strip(), flush=True)
print('en1_aa.log (tail):\n' + dc('RUN tail -n 10 /tmp/en1_aa.log').strip(), flush=True)

# 5. Press MENU inside Android Auto -> verify clean return to BMW menu!
print('PRESSING MENU to exit Android Auto ...', flush=True)
req('POST', '/api/input/key', {'code': 1, 'val': 1}); time.sleep(0.12); req('POST', '/api/input/key', {'code': 1, 'val': 0})
time.sleep(2.5)
png('entrynav1_menu_hook_3_back.png')
print('en1_aa_menu.log (after exit):\n' + dc('RUN cat /tmp/en1_aa_menu.log').strip(), flush=True)
