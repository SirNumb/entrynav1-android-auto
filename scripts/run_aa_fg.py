import socket, subprocess, sys, time

ADB = r'C:\Program Files (x86)\ADB and Fastboot++\adb.exe'
AA_BIN = r'd:\Projects\AI_Idrive\entrynav1\aa\en1_aa'

subprocess.run([ADB, 'start-server'], check=True)
subprocess.run([ADB, 'forward', 'tcp:5277', 'tcp:5277'], check=True)
subprocess.run([ADB, 'logcat', '-c'], check=True)

def dc(line, payload=b'', timeout=40):
    s = socket.create_connection(('127.0.0.1', 9001), timeout=5)
    s.settimeout(timeout)
    s.sendall((line + '\n').encode())
    if payload:
        s.sendall(payload)
    o = b''
    done_tok = b'PONG\n' if line == 'PING' else (b'\n' if line.startswith('PUT ') else b'[exit=')
    while True:
        try:
            d = s.recv(4096)
        except socket.timeout:
            print('\n[host timeout]', flush=True)
            break
        if not d:
            break
        txt = d.decode('utf-8', 'replace')
        sys.stdout.write(txt); sys.stdout.flush()
        o += d
        if done_tok in o and o.endswith(b'\n'):
            break
    s.close()
    return o

data = open(AA_BIN, 'rb').read()
print(f'--- PUSH ({len(data)} B) ---', flush=True)
dc(f'PUT /tmp/en1_aa {len(data)}', payload=data, timeout=15)
print('--- LAUNCHING en1_aa LIVE (18s) ---', flush=True)
dc('RUN . /etc/en1_dev_env; EN1_AA_DUMP_H264=/tmp/aa.h264 exec /tmp/en1_aa --dev "$EN1_AA_DEV" --seconds 18', timeout=30)

lc = subprocess.run([ADB, 'logcat', '-d', '-s', 'CAR.GAL.GAL.LITE:*', 'CAR.GAL.SECURITY.LITE:*', 'CAR.SERVICE.FCD.LITE:*', 'CAR.SERVICE:*', 'CAR.SETUP.SERVICE.LITE:*', 'CAR.STARTUP.LITE:*', 'CAR.FIRST.LITE:*', 'CAR.TOKEN:*', 'GH.CAR.ProxyEP.LITE:*'], capture_output=True, text=True, errors='replace')
print('--- CLEAN PHONE AA LOG ---', flush=True)
print(lc.stdout, flush=True)
