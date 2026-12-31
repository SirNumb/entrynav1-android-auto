"""End-to-end verification of EntryNav1 inside IDEmu's real HTTP server."""
import json
import os
import subprocess
import sys
import time
import urllib.error
import urllib.request

PY = r'd:\Projects\AI_Idrive\IDEmu\python\python.exe'
BASE = 'http://127.0.0.1:8765'

def req(method, path, data=None, raw=False, timeout=15):
    url = BASE + path
    body = json.dumps(data).encode('utf-8') if data is not None else None
    headers = {'Content-Type': 'application/json'} if body is not None else {}
    r = urllib.request.Request(url, data=body, headers=headers, method=method)
    with urllib.request.urlopen(r, timeout=timeout) as resp:
        b = resp.read()
        if raw:
            return resp.status, dict(resp.headers), b
        return resp.status, dict(resp.headers), json.loads(b.decode('utf-8'))

srv = subprocess.Popen(
    [PY, '-X', 'utf8', '-m', 'idemu', 'gui', '--no-browser', '--port', '8765'],
    cwd=r'd:\Projects\AI_Idrive\IDEmu',
    stdout=subprocess.PIPE,
    stderr=subprocess.STDOUT,
)
eid = None
try:
    for _ in range(40):
        try:
            req('GET', '/api/state', timeout=2)
            break
        except Exception:
            time.sleep(0.25)
    else:
        raise RuntimeError('IDEmu server did not start on :8765')
    print('1. Server UP on :8765', flush=True)

    _, _, cat = req('GET', '/api/catalog')
    en1_gen = [g for g in cat['generations'] if g['id'] == 'en1'][0]
    print(f"2. Catalog en1: {en1_gen['name']} level={en1_gen['level']['pct']}% ({en1_gen['level']['name']})", flush=True)

    _, _, pkg = req('GET', '/api/packages?kind=en1')
    print(f"3. Packages en1: ok={pkg['ok']} {pkg['have']}/{pkg['total']} file={pkg['items'][0]['file']} size={pkg['items'][0]['size']:,}", flush=True)
    assert pkg['ok'] and pkg['have'] == 1 and pkg['items'][0]['file'] == 'en1_rtx_rootfs.cpio'

    _, _, st = req('GET', '/api/state')
    existing = [e for e in st.get('envs', []) if e.get('kind') == 'en1']
    if existing:
        eid = existing[0]['id']
        print(f"4. Reusing existing EntryNav1 env: {eid}", flush=True)
    else:
        _, _, env = req('POST', '/api/env/create', {'kind': 'en1', 'name': 'EntryNav1'})
        eid = env['id']
        print(f"4. Created EntryNav1 env: {eid} ({env['name']})", flush=True)

    _, _, bi = req('GET', f'/api/env/{eid}/build')
    print(f"5. Build info: ready={bi.get('ready')} pct={bi.get('pct')} state={bi.get('state')}", flush=True)

    req('POST', f'/api/env/{eid}/start', {})
    print('6. Started EntryNav1 env; waiting for running...', flush=True)
    for i in range(90):
        time.sleep(1)
        _, _, rs = req('GET', '/api/run/status')
        if rs.get('state') == 'running':
            print(f"   [{i}s] state=running pct={rs.get('boot_pct')} seq={rs.get('frame_seq')} fps={rs.get('fps')}", flush=True)
            break
        if rs.get('state') == 'error':
            raise RuntimeError(f"EntryNav1 boot error: {rs.get('error')}")
    else:
        raise RuntimeError('EntryNav1 did not reach running in 90s')

    code, hdrs, rgba = req('GET', '/api/run/frame?fmt=rgba&since=-1', raw=True)
    print(f"7. Frame RGBA: HTTP {code}, {hdrs.get('X-Frame-W')}x{hdrs.get('X-Frame-H')}, seq={hdrs.get('X-Frame-Seq')}, {len(rgba):,} B", flush=True)
    assert code == 200 and len(rgba) == 800 * 480 * 4

    time.sleep(2)
    _, h0, png0 = req('GET', '/api/run/screen.png', raw=True)
    req('POST', '/api/input/rotor', {'delta': 1})
    time.sleep(5)
    _, h1, png1 = req('GET', '/api/run/screen.png', raw=True)
    req('POST', '/api/input/key', {'code': 8, 'val': 1})
    time.sleep(0.3)
    req('POST', '/api/input/key', {'code': 8, 'val': 0})
    time.sleep(5)
    _, h2, png2 = req('GET', '/api/run/screen.png', raw=True)
    print(f"8. Live input over HTTP API: before={len(png0)}B -> rotor(+1)={len(png1)}B -> PRESS={len(png2)}B", flush=True)
    assert png0 != png1 and png1 != png2, 'Expected distinct PNGs after rotor and press!'

    open(r'd:\Projects\AI_Idrive\entrynav1\qemu\e2e_0.png', 'wb').write(png0)
    open(r'd:\Projects\AI_Idrive\entrynav1\qemu\e2e_1_rotor.png', 'wb').write(png1)
    open(r'd:\Projects\AI_Idrive\entrynav1\qemu\e2e_2_press.png', 'wb').write(png2)

    req('POST', f'/api/env/{eid}/stop', {})
    time.sleep(1)
    _, _, rs2 = req('GET', '/api/run/status')
    print(f"9. Stopped cleanly: state={rs2.get('state')}", flush=True)
finally:
    srv.terminate()
    try:
        srv.wait(timeout=5)
    except subprocess.TimeoutExpired:
        srv.kill()
print('E2E PASSED!', flush=True)
