"""Runs the real main program (en1_aa_main.c, state, input, control socket) against a script that plays
the phone and vmostctl. Usage: test_main.py <program>"""
import os, select, signal, socket, stat, subprocess, time
from common import Run, check, ctl, fake_vmostctl, run_all


def address():
    """A local address of its own for each test: a port that one test gives back could go to another one."""
    return '127.%d.%d.%d' % tuple(1 + b % 254 for b in os.urandom(3)), 5277


class Phone:
    def __init__(self, at=None):
        self.srv = socket.create_server(at or address())
        self.at = self.srv.getsockname()
        self.target = '%s:%d' % self.at
        self.c, self.buf = None, b''

    def accept(self, limit=8):
        self.srv.settimeout(limit)
        self.c, _ = self.srv.accept()
        self.buf = b''
        self.expect('hello 1')

    def say(self, t):
        self.c.sendall(t.encode() + b'\n')

    def line(self, limit):
        end = time.monotonic() + limit
        while b'\n' not in self.buf:
            left = end - time.monotonic()
            if left <= 0 or not select.select([self.c], [], [], left)[0]:
                return None
            d = self.c.recv(4096)
            if not d:
                return 'closed'
            self.buf += d
        l, self.buf = self.buf.split(b'\n', 1)
        return l.decode()

    def expect(self, want, limit=3):
        seen, end = [], time.monotonic() + limit
        while time.monotonic() < end:
            l = self.line(end - time.monotonic())
            if l == want:
                return seen
            if l is None or l == 'closed':
                break
            seen.append(l)
        raise AssertionError(f'{want!r} did not come, only {seen}')

    def rest(self, t=0.4):
        out = []
        while (l := self.line(t)) not in (None, 'closed'):
            out.append(l)
        return out


def t_session(d):
    """Controller, control socket, signals, focus, key-frame request, reconnect."""
    vm, ph, sock = fake_vmostctl(d), Phone(), os.path.join(d, 's')
    most = lambda l: os.write(vm, l.encode() + b'\n')
    r = Run(d, ['--tcp', ph.target, '--reconnect', '--menu', 'home', '--ctl', sock])
    ph.accept()
    ph.say('state 7')
    time.sleep(0.5)
    most('e5.01.c10.c.011D2100051E00')
    most('e5.01.c10.c.011D2200081E00')
    ph.expect('rotary 3')
    most('e5.01.c20.c.011D3001001E01')
    ph.expect('key 23')

    # The car takes the screen: the picture goes first, then the phone is told. Nothing brings it back meanwhile.
    ph.rest()
    t0 = time.monotonic()
    ctl(sock, 'car on')
    seen = ph.expect('allow 0')
    check(not seen and time.monotonic() - t0 < 0.3, f'picture taken away too slowly or too late {seen}')
    ph.expect('focus 0')
    r.p.send_signal(signal.SIGUSR1)
    ctl(sock, 'show')
    ph.say('projected')  # the phone takes the screen on its own
    ph.expect('focus 0')  # and is sent back
    most('e5.01.c20.c.011D3001001E01')
    check('allow 1' not in (s := ph.rest()) and 'key 23' not in s, f'picture or key while the car has the screen {s}')
    st = ctl(sock, 'status')
    check(st == 'shown=0 wanted=1 car=1 state=7\n', f'status {st}')
    ctl(sock, 'car off')
    ph.expect('allow 1'); ph.expect('focus 1')

    # Control socket
    check(stat.S_IMODE(os.stat(sock).st_mode) == 0o600, 'mode of the socket')
    check(ctl(sock, 'night on') == 'ok\n', 'night')
    ph.expect('night 1')
    ctl(sock, 'audio off'); ph.expect('audio 0')
    ctl(sock, 'key 87'); ph.expect('key 87')

    # MENU once = home, twice = iDrive. SIGUSR1 comes back.
    most('e5.01.c20.c.011D3501000001')
    ph.expect('key 3')
    most('e5.01.c20.c.011D3601000001')
    ph.expect('allow 0'); ph.expect('focus 0')
    r.p.send_signal(signal.SIGUSR1)
    ph.expect('allow 1'); ph.expect('focus 1')

    # The phone's own "exit" entry
    ph.say('native')
    ph.expect('allow 0')
    check('focus 1' not in ph.rest(), 'the phone gave the screen up and got it back')
    r.p.send_signal(signal.SIGUSR1)
    ph.expect('focus 1')

    # Picture lost: a short focus change, and not again at once
    ph.rest()
    ph.say('lost')
    s = ph.expect('focus 0')
    check(s == ['hold 1'], f'{s}')
    ph.expect('focus 1'); ph.expect('hold 0')
    ph.say('lost')
    check('focus 0' not in ph.rest(1.0), 'asked for a picture twice in a row')

    # End of the session, and a new one. The night setting is still known.
    t0 = time.monotonic()
    ph.say('state 8')
    ph.expect('hold 0')
    ph.accept()
    check(time.monotonic() - t0 > 1.5, f'reconnected without a pause, after {time.monotonic() - t0:.2f} s')
    ph.expect('night 1')
    ph.say('bye')
    ph.accept(15)
    check(r.p.poll() is None, 'ended')
    check(r.end() == 0, 'exit code')
    check(not os.path.exists(sock), 'socket file left')
    with open(os.path.join(d, 'vm.args')) as f:
        check(f.read().split() == ['--reg-shadow=E5.01'], 'vmostctl calls')
    left = subprocess.run(['pgrep', '-f', 'cat ' + d], capture_output=True, text=True).stdout.split()
    check(not left, 'vmostctl left behind')


def t_once(d):
    """Without --reconnect it ends with the session, and MENU leaves at once."""
    vm, ph = fake_vmostctl(d), Phone()
    r = Run(d, ['--tcp', ph.target])
    ph.accept()
    ph.say('state 7')
    time.sleep(0.5)
    os.write(vm, b'e5.01.c20.c.011D3501000001\n')
    ph.expect('allow 0'); ph.expect('focus 0')
    ph.c.close()
    check(r.p.wait(4) == 0, 'exit code after a good session')


def t_old_session(d):
    """Phone still in accessory mode: 8 s limit, USB reset, one more try."""
    fake_vmostctl(d)
    ph = Phone()
    r = Run(d, ['--usb', '--background'], {'FAKE_USB': ph.target, 'FAKE_OLD': '1'})
    ph.accept()
    t0 = time.monotonic()
    ph.accept(20)
    check(8 <= time.monotonic() - t0 < 15, 'time until the second try')
    ph.say('state 7')
    ph.expect('focus 0')  # --background
    ph.c.close()
    check(r.p.wait(4) == 0, 'exit code')
    t = r.text()
    check(t.count('reset=1') == 1 and t.count('reset=0') == 1, t)


def t_no_phone(d):
    """Nobody there, wrong options, no vmostctl, --seconds."""
    nobody = '%s:%d' % address()
    env = {'EN1_VMOSTCTL': '/nonexistent'}
    check(Run(d, ['--tcp', nobody], env=None).p.wait(4) == 1, 'nobody there')
    for a in ([], ['--usb', '--bogus'], ['--usb', '--menu', 'x'], ['--tcp']):
        check(Run(d, a).p.wait(4) == 2, f'{a}')
    check(Run(d, ['--tcp', '127.0.0.1:99999']).p.wait(4) == 1, 'bad port')
    t0 = time.monotonic()
    r = Run(d, ['--tcp', nobody, '--reconnect', '--seconds', '5'])
    r.p.wait(9)
    check(4.5 < time.monotonic() - t0 < 8, '--seconds')
    check(r.text().count('waiting for the phone') == 1 and r.text().count('ended early') == 1, r.text())
    r = Run(d, ['--tcp', nobody, '--reconnect'])
    time.sleep(1)
    t0 = time.monotonic()
    r.end(signal.SIGINT)
    check(time.monotonic() - t0 < 2, 'slow to stop')


def t_wishes(d):
    """What was asked for while no phone was there holds for the next session, and for the one after it."""
    fake_vmostctl(d)
    at = address()
    sock = os.path.join(d, 's')
    r = Run(d, ['--tcp', '%s:%d' % at, '--reconnect', '--ctl', sock])
    end = time.monotonic() + 3
    while 'waiting for the phone' not in r.text() and time.monotonic() < end:
        time.sleep(0.05)
    check(ctl(sock, 'night on') == 'ok\n' and ctl(sock, 'audio off') == 'ok\n', 'answers')
    ph = Phone(at)
    ph.accept()
    ph.expect('night 1')
    ph.say('state 7')
    ph.expect('audio 0')
    ph.say('bye')
    ph.expect('mic stop 1')  # before the session goes
    ph.accept(15)
    ph.expect('night 1')
    ctl(sock, 'audio on')  # the login is not through yet
    time.sleep(0.3)
    ph.say('state 7')
    check(not any(l.startswith('audio') for l in ph.rest()), 'still quiet after "audio on"')
    check(r.end() == 0, 'exit code')


def t_pauses(d):
    """Sessions that fail: the pause grows, also when the phone is away for a moment in between."""
    fake_vmostctl(d)
    ph = Phone()
    r = Run(d, ['--tcp', ph.target, '--reconnect'])
    ph.accept()
    ph.srv.close()
    ph.c.close()
    end = time.monotonic() + 9
    while 'waiting for the phone' not in r.text() and time.monotonic() < end:
        time.sleep(0.05)
    ph = Phone(ph.at)
    ph.accept()
    t0 = time.monotonic()
    ph.c.close()
    ph.accept(15)
    check(time.monotonic() - t0 > 7, f'only {time.monotonic() - t0:.1f} s pause after the second failure')
    r.end()


def t_restart(d):
    """vmostctl ends after its time and is started again without a pause."""
    ph, p = Phone(), os.path.join(d, 'vmostctl')
    with open(p, 'w') as f:
        f.write(f'#!/bin/sh\ndate +%s%N >> "{d}/start"\nsleep 5.5\ndate +%s%N >> "{d}/end"\n')
    os.chmod(p, 0o755)
    r = Run(d, ['--tcp', ph.target])
    ph.accept()
    ph.say('state 7')
    names = [d + '/start', d + '/end']
    read = lambda n: [int(x) / 1e6 for x in open(n)] if os.path.exists(n) else []
    end = time.monotonic() + 9
    while len(read(names[0])) < 2 and time.monotonic() < end:
        time.sleep(0.05)
    gap = read(names[0])[1] - read(names[1])[0]
    check(gap < 150, f'{gap:.0f} ms without vmostctl')
    r.end()


run_all('main program', (t_session, t_once, t_old_session, t_no_phone, t_wishes, t_pauses, t_restart))
