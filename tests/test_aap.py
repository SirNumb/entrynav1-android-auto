"""The whole program with the real micro_aap, mbedTLS and OpenH264 against a script that plays the phone:
version, TLS, channels, a real H.264 video, music, controller, microphone, car on/off, reconnect.
Usage: test_aap.py <program>"""
import os, signal, socket, ssl, struct, subprocess, time
from common import Run, check, ctl, fake_vmostctl, run_all

CONTROL, SENSOR, VIDEO, MUSIC, INPUT, MIC = 0, 1, 3, 4, 8, 9
SETUP, START, STOP, CONFIG, ACK, FOCUS = 0x8000, 0x8001, 0x8002, 0x8003, 0x8004, 0x8008


def varint(n):
    out = b''
    while n > 127:
        out, n = out + bytes([n & 127 | 128]), n >> 7
    return out + bytes([n])


def msg(**f):
    """msg(f1=3) is a protobuf message with field 1 = 3."""
    return b''.join(varint(int(k[1:]) << 3) + varint(v) for k, v in f.items())


def fields(b):
    """Protobuf to {field: [values]}, inner messages stay bytes."""
    out, p = {}, 0

    def num():
        nonlocal p
        v = s = 0
        while True:
            c = b[p]
            p, v, s = p + 1, v | (c & 127) << s, s + 7
            if c < 128:
                return v
    while p < len(b):
        tag = num()
        if tag & 7 == 0:
            v = num()
        elif tag & 7 == 2:
            n = num()
            v, p = b[p:p + n], p + n
        else:
            raise ValueError(f'wire type {tag & 7}')
        out.setdefault(tag >> 3, []).append(v)
    return out


class Phone:
    def __init__(self, ctx):
        self.srv, self.ctx = socket.create_server(('127.0.0.1', 0)), ctx
        self.port = self.srv.getsockname()[1]

    def frame(self, ch, flags, data, total=None):
        self.c.sendall(struct.pack('>BBH', ch, flags, len(data)) + (struct.pack('>I', total) if total else b'') + data)

    def exact(self, n):
        out = b''
        while len(out) < n:
            d = self.c.recv(n - len(out))
            if not d:
                raise EOFError('closed')
            out += d
        return out

    def raw(self):
        ch, flags, n = struct.unpack('>BBH', self.exact(4))
        assert flags & 3 == 3, 'only whole messages are expected'
        return ch, flags, self.exact(n)

    def login(self, limit=15):
        self.srv.settimeout(limit)
        self.c, _ = self.srv.accept()
        self.c.settimeout(10)
        self.waiting = []
        check(self.raw() == (0, 3, b'\0\1\0\1\0\6'), 'version request')
        self.frame(0, 3, b'\0\2\0\1\0\7\0\0')
        self.rx, self.tx = ssl.MemoryBIO(), ssl.MemoryBIO()
        self.tls = self.ctx.wrap_bio(self.rx, self.tx, server_side=True)
        done = False
        while not done:
            ch, flags, d = self.raw()
            assert (ch, flags, d[:2]) == (0, 3, b'\0\3'), d[:20]
            self.rx.write(d[2:])
            try:
                self.tls.do_handshake()
                done = True
            except ssl.SSLWantReadError:
                pass
            if self.tx.pending:
                self.frame(0, 3, b'\0\3' + self.tx.read())
        check(self.raw()[2][:2] == b'\0\4', 'login complete')
        self.send(CONTROL, 5, b'')
        return fields(self.expect(CONTROL, 6))

    def send(self, ch, mid, body=b'', control=0):
        """Encrypted, in pieces of 16000 bytes when it is long."""
        d = struct.pack('>H', mid) + body
        parts = [d[i:i + 16000] for i in range(0, len(d), 16000)]
        for i, p in enumerate(parts):
            self.tls.write(p)
            first, last = i == 0, i == len(parts) - 1
            self.frame(ch, 8 | control | first | last << 1, self.tx.read(), len(d) if first and not last else None)

    def next(self):
        """Next message; pings are answered here."""
        while True:
            ch, flags, d = self.raw()
            assert flags & 8, 'not encrypted'
            self.rx.write(d)
            d = self.tls.read(65536)
            mid = struct.unpack('>H', d[:2])[0]
            if (ch, mid) == (CONTROL, 11):
                self.send(CONTROL, 12, d[2:])
            else:
                return ch, mid, d[2:]

    def expect(self, ch, mid, want=None, limit=6):
        """Waits for a message; what comes in between is kept for later calls."""
        end = time.monotonic() + limit
        for i, m in enumerate(self.waiting):
            if m[:2] == (ch, mid) and (want is None or want(m[2])):
                return self.waiting.pop(i)[2]
        while time.monotonic() < end:
            m = self.next()
            if m[:2] == (ch, mid) and (want is None or want(m[2])):
                return m[2]
            self.waiting.append(m)
        raise AssertionError(f'channel {ch} message {mid:#x} did not come, only {[(c, hex(i)) for c, i, _ in self.waiting]}')

    def open(self, ch):
        self.send(ch, 7, msg(f1=0, f2=ch), control=4)
        check(fields(self.expect(ch, 8))[1] == [0], f'channel {ch} not opened')

    def start_video(self, session):
        self.open(VIDEO)
        self.send(VIDEO, SETUP, msg(f1=3))
        check(fields(self.expect(VIDEO, CONFIG))[1] == [2], 'video not ready')
        check(fields(self.expect(VIDEO, FOCUS))[1] == [1], 'no video focus')
        self.send(VIDEO, START, msg(f1=session, f2=0))

    def play(self, pictures, session):
        for p in pictures:
            self.send(VIDEO, 0, struct.pack('>Q', time.monotonic_ns() // 1000) + p)
            check(fields(self.expect(VIDEO, ACK))[1] == [session], 'picture not confirmed')


def video(d):
    """60 pictures of 800x480, too large for one frame. The first square gets brighter every 10 pictures."""
    f = os.path.join(d, 'v.h264')
    lum = "if(lt(X,32)*lt(Y,32),40+20*floor(N/10),random(1)*255)"
    subprocess.run(['ffmpeg', '-v', 'error', '-f', 'lavfi', '-i', f"color=c=gray:s=800x480:r=30:d=2,geq=lum='{lum}':cb=128:cr=128",
                    '-c:v', 'libx264', '-profile:v', 'baseline', '-preset', 'ultrafast', '-qp', '30', '-g', '30',
                    '-bsf:v', 'h264_metadata=aud=insert', '-f', 'h264', f], check=True,
                   env={k: v for k, v in os.environ.items() if k != 'LD_LIBRARY_PATH'})  # not our fake libasound
    with open(f, 'rb') as h:
        parts = h.read().split(b'\0\0\0\1\x09')[1:]
    pics = [p[p.index(b'\0\0\0\1'):] if b'\0\0\0\1' in p[:8] else p[p.index(b'\0\0\1'):] for p in parts]
    assert len(pics) == 60 and max(map(len, pics)) > 40000, (len(pics), max(map(len, pics)))
    return pics


def near(got, want):
    return all(any(abs(g - w) <= 4 for g in got) for w in want)


def t_drive(d):
    subprocess.run(['openssl', 'req', '-x509', '-newkey', 'rsa:2048', '-nodes', '-keyout', d + '/k.pem', '-out', d + '/c.pem',
                    '-days', '2', '-subj', '/CN=test'], check=True, capture_output=True)
    ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    ctx.load_cert_chain(d + '/c.pem', d + '/k.pem')
    ctx.maximum_version = ssl.TLSVersion.TLSv1_2
    pics, vm, ph = video(d), fake_vmostctl(d), Phone(ctx)
    most = lambda l: os.write(vm, l.encode() + b'\n')
    with open(d + '/asound.names', 'w') as f:
        f.write('default\nmic\n')
    gfx, sock = d + '/gfx.log', d + '/s'

    def screen():
        if not os.path.exists(gfx):
            return []
        with open(gfx) as f:
            return [(a, int(b)) for a, b in (l.split() for l in f if l.endswith('\n'))]

    def until(f, what, limit=5):
        end = time.monotonic() + limit
        while not f():
            assert time.monotonic() < end, (what, screen()[-5:])
            time.sleep(0.02)
        check(True, what)
    r = Run(d, ['--tcp', f'127.0.0.1:{ph.port}', '--reconnect', '--menu', 'home', '--ctl', sock],
            {'FAKE_GFX_LOG': gfx, 'EN1_ALSA_MIC': 'mic'})
    info = ph.login()
    check(len(info[1]) >= 7, f'channels offered: {len(info[1])}')
    for ch in (SENSOR, MUSIC, INPUT, MIC):
        ph.open(ch)

    # Day and night
    ph.send(SENSOR, 0x8001, msg(f1=10, f2=0))
    night = lambda want: lambda b: 10 in (m := fields(b)) and fields(m[10][0]).get(1) == [want]
    ph.expect(SENSOR, 0x8003, night(0))

    # A real video: every picture is confirmed, and it is on the screen
    ph.start_video(5)
    ph.play(pics, 5)
    levels = [40 + 20 * i for i in range(6)]
    until(lambda: near([n for k, n in screen() if k == 'picture'], levels), 'pictures on the screen')
    check(screen()[0][0] == 'picture' and ('show', 0) in screen(), f'shown before the first picture {screen()[:3]}')
    ctl(sock, 'night on')
    ph.expect(SENSOR, 0x8003, night(1))

    # Music
    ph.send(MUSIC, SETUP, msg(f1=1))
    ph.expect(MUSIC, CONFIG)
    ph.send(MUSIC, START, msg(f1=9, f2=0))
    for _ in range(24):
        ph.send(MUSIC, 0, bytes(8) + struct.pack('<hh', 7000, -7000) * 2048)
        check(fields(ph.expect(MUSIC, ACK))[1] == [9], 'sound not confirmed')
    pcm = lambda: open(d + '/asound.pcm', 'rb').read() if os.path.exists(d + '/asound.pcm') else b''
    until(lambda: pcm().count(struct.pack('<hh', 7000, -7000)) > 20000, 'music')

    # Controller: knob, press (down and up), Assistant microphone
    most('e5.01.c10.c.011D2100051E00')
    most('e5.01.c10.c.011D2200081E00')
    rel = lambda b: (m := fields(b)).get(6) and fields(fields(m[6][0])[1][0])
    check(rel(ph.expect(INPUT, 0x8001, rel)) == {1: [65536], 2: [3]}, 'knob')
    most('e5.01.c20.c.011D3001001E01')
    key = lambda code, down: lambda b: (m := fields(b)).get(4) and (k := fields(fields(m[4][0])[1][0]))[1] == [code] and k[2] == [down]
    ph.expect(INPUT, 0x8001, key(23, 1))
    ph.expect(INPUT, 0x8001, key(23, 0))
    ph.send(MIC, 0x8005, msg(f1=1))
    ph.expect(MIC, 0x8006)
    for _ in range(10):
        check(len(ph.expect(MIC, 0)) > 100, 'microphone')
    ph.send(MIC, 0x8005, msg(f1=0))
    ph.expect(MIC, 0x8006)

    # The car takes the screen in the middle of a video, and gives it back
    ph.waiting.clear()
    ph.play(pics[:15], 5)
    t0 = time.monotonic()
    ctl(sock, 'car on')
    until(lambda: [k for k, _ in screen() if k != 'picture'][-1] == 'hide', 'hidden for the car', 1)
    check(time.monotonic() - t0 < 0.5, 'too slow')
    ph.expect(VIDEO, FOCUS, lambda b: fields(b)[1] == [2])
    ph.send(VIDEO, 0x8007, msg(f2=1))  # the phone asks for the screen
    ph.play(pics[15:30], 5)
    check([k for k, _ in screen() if k != 'picture'][-1] == 'hide', 'the phone took the screen from the car')
    ph.waiting.clear()
    ctl(sock, 'car off')
    ph.expect(VIDEO, FOCUS, lambda b: fields(b)[1] == [1])
    ph.play(pics[30:], 5)
    until(lambda: [k for k, _ in screen() if k != 'picture'][-1] == 'show', 'back after the car')

    ctl(sock, 'audio off')
    ph.expect(CONTROL, 19)

    # The phone says goodbye; a second session works the same; then the cable is pulled
    ph.send(CONTROL, 15, msg(f1=1))
    ph.expect(CONTROL, 16)
    n = len(screen())
    ph.login()
    ph.open(SENSOR)
    ph.send(SENSOR, 0x8001, msg(f1=10, f2=0))
    ph.expect(SENSOR, 0x8003, night(1))  # still night
    ph.open(MIC)
    ph.start_video(6)
    ph.play(pics, 6)
    until(lambda: near([v for k, v in screen()[n:] if k == 'picture'], levels), 'pictures in the second session')
    ph.send(MIC, 0x8005, msg(f1=1))  # the Assistant listens while the cable is pulled
    ph.expect(MIC, 0)
    ph.c.close()
    until(lambda: [k for k, _ in screen() if k != 'picture'][-1] == 'hide', 'picture left after the cable was pulled')
    ph.login()
    check(r.p.poll() is None, 'ended')
    check(r.end() == 0, 'exit code ' + r.text()[-1500:])


run_all('with the real micro_aap', (t_drive,))
