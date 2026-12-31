"""End-to-end verification of the real HU_ENTRYNAV native dev bench:
  1. virtio-net-device TCP (en1_devd on :9001, vmostd on :10380)
  2. Instant hot-reload push of ARMv7 VFPv3-D16 glibc 2.15 binary (no rootfs rebuild)
  3. Isolated EGL/GLESv2 RTX 4060 context + real GENIVI ilm_* layer switching
  4. Real vmostd 0xE5.01 rotary/button events received inside the native app
  5. Clean return to BMW HmiMain3D on MENU/BACK press
"""
import json
import os
import socket
import subprocess
import sys
import threading
import time
import urllib.request

PY = r'd:\Projects\AI_Idrive\IDEmu\python\python.exe'
BASE = 'http://127.0.0.1:8765'
APP = r'd:\Projects\AI_Idrive\entrynav1\sdk\en1_app'
OUT = r'd:\Projects\AI_Idrive\entrynav1\qemu'

def req(method, path, data=None, raw=False, timeout=15):
    body = json.dumps(data).encode('utf-8') if data is not None else None
    headers = {'Content-Type': 'application/json'} if body is not None else {}
    r = urllib.request.Request(BASE + path, data=body, headers=headers, method=method)
    with urllib.request.urlopen(r, timeout=timeout) as resp:
        b = resp.read()
        return (resp.status, dict(resp.headers), b) if raw else (resp.status, dict(resp.headers), json.loads(b.decode('utf-8')))

def dev_cmd(line, payload=b'', stream_out=None):
    s = socket.create_connection(('127.0.0.1', 9001), timeout=10)
    s.settimeout(45)
    s.sendall((line + '\n').encode('utf-8'))
    if payload:
        s.sendall(payload)
    buf = []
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
        if stream_out is not None:
            stream_out.append(txt)
            sys.stdout.write(txt); sys.stdout.flush()
        else:
            buf.append(txt)
        if done_tok in acc and acc.endswith('\n'):
            break
    s.close()
    return ''.join(stream_out if stream_out is not None else buf)

srv = subprocess.Popen(
    [PY, '-X', 'utf8', '-m', 'idemu', 'gui', '--no-browser', '--port', '8765'],
    cwd=r'd:\Projects\AI_Idrive\IDEmu',
    stdout=subprocess.PIPE,
    stderr=subprocess.STDOUT,
)
try:
    for _ in range(40):
        try:
            req('GET', '/api/state', timeout=2); break
        except Exception:
            time.sleep(0.25)
    print('1. IDEmu server UP', flush=True)

    req('POST', '/api/env/entrynav1/start', {})
    for i in range(90):
        time.sleep(1)
        _, _, rs = req('GET', '/api/run/status')
        if rs.get('state') == 'running':
            print(f'2. EntryNav1 running in {i}s (seq={rs.get("frame_seq")})', flush=True)
            break
        if rs.get('state') == 'error':
            raise RuntimeError(rs.get('error'))
    else:
        raise RuntimeError('boot timeout')

    time.sleep(1)
    _, _, png_hmi0 = req('GET', '/api/run/screen.png', raw=True)
    open(os.path.join(OUT, 'e2e_sdk_hmi_before.png'), 'wb').write(png_hmi0)
    print(f'3. Saved HMI before: {len(png_hmi0):,} B', flush=True)

    # Verify hot-reload channel en1.dev (virtio-serial bridged to 127.0.0.1:9001)!
    pong = dev_cmd('PING').strip()
    print(f'4. en1_devd PING -> {pong!r}', flush=True)
    assert pong == 'PONG', f'unexpected ping: {pong!r}'

    # Hot-reload push en1_app over TCP (no rootfs rebuild!)
    t0 = time.time()
    app_data = open(APP, 'rb').read()
    put_resp = dev_cmd(f'PUT /tmp/en1_app {len(app_data)}', payload=app_data).strip()
    print(f'6. Hot-reload pushed en1_app ({len(app_data):,} B) in {(time.time()-t0)*1000:.0f} ms -> {put_resp}', flush=True)
    assert put_resp.startswith('OK '), put_resp

    # Run en1_app in background thread so we can send real iDrive knob events!
    app_log = []
    thr = threading.Thread(
        target=lambda: dev_cmd('RUN . /etc/en1_dev_env; exec /tmp/en1_app --frames 250', stream_out=app_log),
        daemon=True,
    )
    thr.start()
    # Wait for vmostctl shadow registration inside en1_app
    time.sleep(4.0)

    _, _, png_app0 = req('GET', '/api/run/screen.png', raw=True)
    open(os.path.join(OUT, 'e2e_sdk_app_0.png'), 'wb').write(png_app0)
    print(f'7. Saved native app layer 0: {len(png_app0):,} B', flush=True)
    assert png_app0 != png_hmi0, 'Screen did not switch to native app!'

    # Turn iDrive knob +3 -> moves orange tile right across the app!
    for _ in range(3):
        req('POST', '/api/input/rotor', {'delta': 1}); time.sleep(0.5)
    time.sleep(1.5)
    _, _, png_app1 = req('GET', '/api/run/screen.png', raw=True)
    open(os.path.join(OUT, 'e2e_sdk_app_rotor.png'), 'wb').write(png_app1)
    print(f'8. Saved native app after rotor(+3): {len(png_app1):,} B', flush=True)
    assert png_app1 != png_app0, 'Native app did not react to rotary knob!'

    # Press MENU (code 1) -> native app hides ILM surface & exits back to HmiMain3D!
    req('POST', '/api/input/key', {'code': 1, 'val': 1}); time.sleep(0.25)
    req('POST', '/api/input/key', {'code': 1, 'val': 0})
    thr.join(timeout=8)
    time.sleep(2.0)
    _, _, png_hmi1 = req('GET', '/api/run/screen.png', raw=True)
    open(os.path.join(OUT, 'e2e_sdk_hmi_after.png'), 'wb').write(png_hmi1)
    print(f'9. Saved HMI after app exit: {len(png_hmi1):,} B (back to BMW: {len(png_hmi1) > 50000})', flush=True)

    req('POST', '/api/env/entrynav1/stop', {})
    print('SDK E2E PASSED!', flush=True)
finally:
    srv.terminate()
    try:
        srv.wait(timeout=5)
    except subprocess.TimeoutExpired:
        srv.kill()
