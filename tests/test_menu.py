"""en1_aa_menu against a stand-in for dlt-daemon. Usage: test_menu.py <program> <port> <file prefix>"""
import os, signal, socket, subprocess, sys, tempfile, time

EXE, PORT, FILES = os.path.abspath(sys.argv[1]), int(sys.argv[2]), sys.argv[3]
CLICK = b'DLT\x01\x00junkStarting activity COnlineActivitySelection\x00\x02'
checks = 0


def check(c, what):
    global checks
    checks += 1
    if not c:
        raise AssertionError((what, open('menu.log').read()))


def wait(f, t):
    end = time.monotonic() + t
    while time.monotonic() < end:
        if f():
            return True
        time.sleep(0.05)
    return False


d = os.getcwd()
for f in ('calls', FILES + '.pid'):
    if os.path.exists(f):
        os.unlink(f)
aa = os.path.join(d, 'en1_aa_fake.py')
with open(aa, 'w') as f:
    f.write(f'''#!/usr/bin/python3
import signal, sys, time
def say(t): open("{d}/calls", "a").write(t + "\\n")
signal.signal(signal.SIGUSR1, lambda *a: say("show"))
signal.signal(signal.SIGTERM, lambda *a: (say("term"), sys.exit(0)))
say("start " + " ".join(sys.argv[1:]))
while True: time.sleep(0.05)
''')
os.chmod(aa, 0o755)
calls = lambda: open('calls').read().splitlines() if os.path.exists('calls') else []

srv = socket.create_server(('127.0.0.1', PORT))
srv.settimeout(5)
p = subprocess.Popen([EXE, '--', '--usb', '--reconnect'], stdout=open('menu.log', 'w'), stderr=subprocess.STDOUT,
                     env=dict(os.environ, EN1_AA_BIN=aa))
try:
    c, _ = srv.accept()
    c.sendall(CLICK)  # old log lines right after connecting
    time.sleep(1.2)
    check(calls() == [], 'old line taken for a click')
    c.sendall(CLICK[:20])
    time.sleep(0.1)
    c.sendall(CLICK[20:])  # in two pieces
    check(wait(lambda: calls() == ['start --usb --reconnect'], 3), 'start')
    c.sendall(CLICK)  # too early for the signal
    time.sleep(0.3)
    check(len(calls()) == 1, 'signal right after the start')
    time.sleep(2)
    c.sendall(CLICK)
    check(wait(lambda: calls()[-1] == 'show', 2), 'show')
    pid = int(open(FILES + '.pid').read())
    os.kill(pid, signal.SIGKILL)
    check(wait(lambda: 'exited' in open('menu.log').read(), 2), 'end not noticed without a log line')
    # An old pid file with the number of another program
    other = subprocess.Popen(['sleep', '30'])
    open(FILES + '.pid', 'w').write(f'{other.pid}\n')
    time.sleep(2)
    c.sendall(CLICK)
    check(wait(lambda: len(calls()) == 3 and calls()[-1].startswith('start'), 3), 'second start')
    check(other.poll() is None, 'hit another program')
    other.kill()
    c.close()  # dlt-daemon starts anew
    c, _ = srv.accept()
    p.send_signal(signal.SIGTERM)
    check(p.wait(4) == 0 and calls()[-1] == 'term', 'stop')
finally:
    p.kill()
print(f'ok menu watcher ({checks} checks)')
