"""Push and run a compiled native EntryNav1 binary over real virtio-net TCP (127.0.0.1:9001)."""
import os
import socket
import sys

HOST = '127.0.0.1'
PORT = 9001

def send_cmd(line, payload=b'', stream=False):
    s = socket.create_connection((HOST, PORT), timeout=10)
    s.settimeout(60 if stream else 15)
    s.sendall((line + '\n').encode('utf-8'))
    if payload:
        s.sendall(payload)
    out = []
    done_tok = None
    if line == 'PING':
        done_tok = 'PONG\n'
    elif line.startswith('PUT '):
        done_tok = '\n'
    elif line.startswith('RUN '):
        done_tok = '[exit='
    acc = ''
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
            sys.stdout.write(txt)
            sys.stdout.flush()
        else:
            out.append(d)
        if done_tok and done_tok in acc and acc.endswith('\n'):
            break
    s.close()
    return b''.join(out).decode('utf-8', 'replace')

def main():
    if len(sys.argv) < 2:
        print('Usage: push_run.py <local_binary> [args...]')
        print('       push_run.py --run <remote_cmd>')
        print('       push_run.py --ping')
        sys.exit(2)
    if sys.argv[1] == '--ping':
        print(send_cmd('PING').strip())
        return
    if sys.argv[1] == '--run':
        send_cmd('RUN ' + ' '.join(sys.argv[2:]), stream=True)
        return
    local = sys.argv[1]
    remote = '/tmp/' + os.path.basename(local)
    data = open(local, 'rb').read()
    resp = send_cmd(f'PUT {remote} {len(data)}', payload=data).strip()
    print(f'[push] {local} -> {remote} ({len(data):,} B): {resp}')
    assert resp.startswith('OK '), resp
    args = ' '.join(sys.argv[2:])
    cmd = f'. /etc/en1_dev_env; exec {remote} {args}'
    print(f'[run]  {cmd}')
    send_cmd('RUN ' + cmd, stream=True)

if __name__ == '__main__':
    main()
