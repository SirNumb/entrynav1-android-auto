"""Quick ground-truth wire framing inspector for en1_aa.
Starts a local TCP mock on 127.0.0.1:5277? No, 5277 may be adb-forwarded.
Instead pushes en1_aa? Wait: en1_aa is inside QEMU, let's check if we can
run a 3-second test or just inspect how mbedTLS + aap_session frames bytes."""
import hashlib, os, socket, struct, subprocess, threading, time

# Check what localhost:5277 currently is (adb forward dies when run_command exits).
# So let's check en1_aa's exact wire output by connecting through a tiny relay!
# Even simpler: run a TLS-less frame check by watching en1.aa -> mock server on 127.0.0.1:5277.
s = socket.socket()
s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
s.bind(('127.0.0.1', 5277))
s.listen(1)
s.settimeout(25)
print('Mock AAP server listening on 127.0.0.1:5277', flush=True)

def dev_cmd(line, payload=b'', timeout=20):
    c = socket.create_connection(('127.0.0.1', 9001), timeout=5)
    c.settimeout(timeout)
    c.sendall((line + '\n').encode())
    if payload:
        c.sendall(payload)
    out = b''
    done_tok = b'\n' if line.startswith('PUT ') else b'[exit='
    while True:
        try:
            d = c.recv(4096)
        except socket.timeout:
            break
        if not d:
            break
        out += d
        if done_tok in out and out.endswith(b'\n'):
            break
    c.close()
    return out.decode('utf-8', 'replace')

data = open(r'd:\Projects\AI_Idrive\entrynav1\aa\en1_aa', 'rb').read()
print('PUSH:', dev_cmd(f'PUT /tmp/en1_aa {len(data)}', payload=data).strip(), flush=True)

t = threading.Thread(target=lambda: print('GUEST:\n' + dev_cmd('RUN . /etc/en1_dev_env; exec /tmp/en1_aa --dev "$EN1_AA_DEV" --seconds 4')), daemon=True)
t.start()

try:
    conn, addr = s.accept()
    print('ACCEPTED from', addr, flush=True)
    conn.settimeout(5)
    data = b''
    while True:
        try:
            d = conn.recv(4096)
        except socket.timeout:
            break
        if not d:
            break
        data += d
        print(f'RX {len(d)} B: {d[:32].hex()}', flush=True)
    print(f'Total RX: {len(data)} B: {data.hex()}', flush=True)
    conn.close()
except Exception as e:
    print('ERR:', e, flush=True)
s.close()
t.join(timeout=10)
