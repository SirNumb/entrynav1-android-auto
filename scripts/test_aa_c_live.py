import json, os, socket, subprocess, sys, time, urllib.request

ADB = r'C:\Program Files (x86)\ADB and Fastboot++\adb.exe'
BASE = 'http://127.0.0.1:8765'
AA_BIN = r'd:\Projects\AI_Idrive\entrynav1\aa\en1_aa_c'

def req(method, path, data=None, timeout=15):
    body = json.dumps(data).encode('utf-8') if data is not None else None
    headers = {'Content-Type': 'application/json'} if body is not None else {}
    r = urllib.request.Request(BASE + path, data=body, headers=headers, method=method)
    with urllib.request.urlopen(r, timeout=timeout) as resp:
        return json.loads(resp.read().decode('utf-8'))

def dev_cmd(line, payload=b'', stream=False, timeout=35):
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

subprocess.run([ADB, 'start-server'], check=True)
subprocess.run([ADB, 'forward', 'tcp:5277', 'tcp:5277'], check=True)
print('1. ADB forwarded :5277. Checking phone ss:', flush=True)
print(subprocess.run([ADB, 'shell', 'ss -tn | grep 5277 || true'], capture_output=True, text=True).stdout.strip() or '   (clean!)', flush=True)

st = req('GET', '/api/run/status')
if st.get('state') not in ('running', 'booting'):
    print('2. Starting EntryNav1 ...', flush=True)
    req('POST', '/api/env/entrynav1/start', {})
for i in range(90):
    rs = req('GET', '/api/run/status')
    if rs.get('state') == 'running':
        print(f"   EntryNav1 running in {i}s!", flush=True)
        break
    if rs.get('state') == 'error':
        raise RuntimeError(rs.get('error'))
    time.sleep(1)

data = open(AA_BIN, 'rb').read()
resp = dev_cmd(f'PUT /tmp/en1_aa {len(data)}', payload=data).strip()
print(f'3. Pushed en1_aa_c ({len(data):,} B) -> {resp}', flush=True)

print('4. Running live Android Auto handshake (15s) ...', flush=True)
dev_cmd('RUN . /etc/en1_dev_env; EN1_AA_DUMP_H264=/tmp/aa.h264 /tmp/en1_aa --dev "$EN1_AA_DEV" --seconds 15', stream=True, timeout=30)
print('5. Checking /tmp/aa.h264:', flush=True)
dev_cmd('RUN ls -la /tmp/aa.h264 2>&1 || true', stream=True, timeout=10)
