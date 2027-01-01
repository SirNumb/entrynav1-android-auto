"""The TLS part against Python's TLS server, which asks for a client certificate as the phone does.
Usage: test_tls.py <program>"""
import os, socket, ssl, subprocess, sys

subprocess.run(['openssl', 'req', '-x509', '-newkey', 'rsa:2048', '-nodes', '-keyout', 'k.pem', '-out', 'c.pem',
                '-days', '2', '-subj', '/CN=test'], check=True, capture_output=True)
a, b = socket.socketpair()
p = subprocess.Popen([os.path.abspath(sys.argv[1])], stdin=b, stdout=b, stderr=open('log', 'w'))
b.close()
a.settimeout(20)
ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
ctx.load_cert_chain('c.pem', 'k.pem')
ctx.maximum_version = ssl.TLSVersion.TLSv1_2
s = ctx.wrap_socket(a, server_side=True)
checks = 0
assert s.recv(1) == b'!'  # logged in
for n in (1, 5, 999, 4096, 16000):
    d = os.urandom(n)
    s.sendall(d)
    got = b''
    while len(got) < n:
        got += s.recv(65536)
    assert got == d, n
    checks += 1
version = s.version()
socket.socket(fileno=s.detach()).shutdown(socket.SHUT_WR)
rc = p.wait(30)
assert rc == 0, (rc, open('log').read()[-2000:])
print(f'ok TLS ({checks + 3} checks, {version})')
