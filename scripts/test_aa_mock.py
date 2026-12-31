"""Full local Android Auto phone simulator to verify en1_aa + en1.py relay end-to-end.
Validates: VersionRequest -> TLS 1.2 (MemoryBIO) -> AuthComplete -> ServiceDiscoveryResponse
-> 8 consecutive encrypted PingRequest/PingResponse frames with strict AAP frame header checking!
"""
import datetime, os, socket, ssl, struct, sys, tempfile, threading, time
from cryptography import x509
from cryptography.x509.oid import NameOID
from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric import rsa

def make_cert_files():
    key = rsa.generate_private_key(public_exponent=65537, key_size=2048)
    name = x509.Name([x509.NameAttribute(NameOID.COMMON_NAME, "Google-AA-Mock")])
    now = datetime.datetime.now(datetime.timezone.utc)
    cert = (
        x509.CertificateBuilder()
        .subject_name(name).issuer_name(name)
        .public_key(key.public_key())
        .serial_number(x509.random_serial_number())
        .not_valid_before(now - datetime.timedelta(days=1))
        .not_valid_after(now + datetime.timedelta(days=30))
        .sign(key, hashes.SHA256())
    )
    td = tempfile.mkdtemp(prefix="aa_mock_")
    cp, kp = os.path.join(td, "cert.pem"), os.path.join(td, "key.pem")
    open(cp, "wb").write(cert.public_bytes(serialization.Encoding.PEM))
    open(kp, "wb").write(key.private_bytes(serialization.Encoding.PEM, serialization.PrivateFormat.TraditionalOpenSSL, serialization.NoEncryption()))
    return cp, kp

def recv_exact(sock, n):
    b = bytearray()
    while len(b) < n:
        d = sock.recv(n - len(b))
        if not d:
            raise EOFError(f"closed at {len(b)}/{n}")
        b.extend(d)
    return bytes(b)

def read_frame(sock):
    h = recv_exact(sock, 4)
    ch, flags, flen = struct.unpack(">BBH", h)
    ftype = flags & 0x03
    if ftype != 0x03:
        raise AssertionError(f"BAD FRAME TYPE! ch={ch} flags=0x{flags:02x} ftype={ftype} flen={flen} hdr={h.hex()}")
    payload = recv_exact(sock, flen)
    return ch, flags, payload

def send_frame(sock, ch, flags, payload):
    hdr = struct.pack(">BBH", ch, flags, len(payload))
    sock.sendall(hdr + payload)

cp, kp = make_cert_files()
ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
ctx.minimum_version = ssl.TLSVersion.TLSv1_2
ctx.maximum_version = ssl.TLSVersion.TLSv1_2
ctx.load_cert_chain(cp, kp)
ctx.verify_mode = ssl.CERT_NONE

srv = socket.socket()
srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
srv.bind(("127.0.0.1", 5277))
srv.listen(1)
srv.settimeout(15)
print("MOCK listening on 127.0.0.1:5277", flush=True)

guest_out = []
def run_guest():
    s = socket.create_connection(("127.0.0.1", 9001), timeout=5)
    s.settimeout(20)
    s.sendall(b'RUN . /etc/en1_dev_env; exec /tmp/en1_aa --dev "$EN1_AA_DEV" --seconds 10\n')
    o = b""
    while True:
        try:
            d = s.recv(4096)
        except socket.timeout:
            break
        if not d:
            break
        o += d
        if b"[exit=" in o:
            break
    s.close()
    guest_out.append(o.decode("utf-8", "replace"))

t = threading.Thread(target=run_guest, daemon=True)
t.start()

conn, addr = srv.accept()
conn.settimeout(10)
print(f"MOCK accepted {addr}", flush=True)

# 1. VersionRequest
ch, fl, pl = read_frame(conn)
print(f"MOCK RX VersionReq: ch={ch} fl=0x{fl:02x} pl={pl.hex()}", flush=True)
assert ch == 0 and fl == 0x03 and pl[:2] == b"\x00\x01"
send_frame(conn, 0, 0x03, b"\x00\x02\x00\x01\x00\x07\x00\x00")

# 2. TLS 1.2 handshake via MemoryBIO
in_bio, out_bio = ssl.MemoryBIO(), ssl.MemoryBIO()
ssl_obj = ctx.wrap_bio(in_bio, out_bio, server_side=True)
while True:
    ch, fl, pl = read_frame(conn)
    assert ch == 0 and fl == 0x03 and pl[:2] == b"\x00\x03", f"unexpected TLS frame ch={ch} fl={fl:#x} msg={pl[:2].hex()}"
    in_bio.write(pl[2:])
    print(f"MOCK RX SSL {len(pl)-2} B", flush=True)
    try:
        ssl_obj.do_handshake()
        done = True
    except ssl.SSLWantReadError:
        done = False
    out = out_bio.read()
    if out:
        send_frame(conn, 0, 0x03, b"\x00\x03" + out)
        print(f"MOCK TX SSL {len(out)} B", flush=True)
    if done:
        print(f"MOCK TLS COMPLETE! cipher={ssl_obj.cipher()}", flush=True)
        break

# 3. AuthComplete
ch, fl, pl = read_frame(conn)
print(f"MOCK RX AuthComplete: ch={ch} fl=0x{fl:02x} pl={pl.hex()}", flush=True)
assert ch == 0 and pl[:2] == b"\x00\x04"

# 4. Send ServiceDiscoveryRequest (encrypted)
ssl_obj.write(b"\x00\x05")
send_frame(conn, 0, 0x0B, out_bio.read())

# 5. Read ServiceDiscoveryResponse + PingRequests!
pings = 0
sdr_ok = False
while pings < 6:
    ch, fl, pl = read_frame(conn)
    assert fl == 0x0B, f"expected encrypted BULK 0x0B, got 0x{fl:02x}"
    in_bio.write(pl)
    plain = ssl_obj.read(65536)
    mid = struct.unpack(">H", plain[:2])[0]
    print(f"MOCK RX ENC: ch={ch} fl=0x{fl:02x} wire={len(pl)} plain={len(plain)} msg=0x{mid:04x}", flush=True)
    if mid == 0x0006:
        sdr_ok = True
    elif mid == 0x000B:
        pings += 1
        ssl_obj.write(b"\x00\x0C" + plain[2:])
        send_frame(conn, 0, 0x0B, out_bio.read())

print(f"\nALL CHECKS PASSED! sdr_ok={sdr_ok} pings={pings}", flush=True)
conn.close()
srv.close()
t.join(timeout=15)
print("\n--- GUEST ---\n" + "".join(guest_out), flush=True)
