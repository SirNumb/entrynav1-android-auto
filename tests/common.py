"""Shared by the tests that run a whole program."""
import os, signal, socket, subprocess, sys, threading

EXE = os.path.abspath(sys.argv[1])
checks = [0]
started = []


def check(c, what):
    checks[0] += 1
    if not c:
        raise AssertionError(what)


class Run:
    def __init__(self, d, args, env=None):
        self.d = d
        self.log = open(os.path.join(d, 'log'), 'w+')
        e = dict(os.environ, EN1_VMOSTCTL=os.path.join(d, 'vmostctl'), **(env or {}))
        self.p = subprocess.Popen([EXE] + args, stdout=self.log, stderr=self.log, env=e, cwd=d)
        started.append(self)

    def text(self):
        with open(os.path.join(self.d, 'log')) as f:
            return f.read()

    def end(self, sig=signal.SIGTERM, limit=6):
        if sig:
            self.p.send_signal(sig)
        return self.p.wait(limit)


def fake_vmostctl(d):
    p = os.path.join(d, 'vmostctl')
    with open(p, 'w') as f:
        f.write('#!/bin/sh\necho "$1" >> "%s/vm.args"\nexec cat "%s/vm"\n' % (d, d))
    os.chmod(p, 0o755)
    os.mkfifo(os.path.join(d, 'vm'))
    return os.open(os.path.join(d, 'vm'), os.O_RDWR)


def ctl(path, cmd):
    s = socket.socket(socket.AF_UNIX)
    s.settimeout(3)
    s.connect(path)
    s.sendall(cmd.encode() + b'\n')
    r = s.recv(200).decode()
    s.close()
    return r


def run_all(name, tests):
    """Each test in a thread and a folder of its own."""
    import tempfile
    failed = []

    def one(t):
        with tempfile.TemporaryDirectory(prefix='en1') as d:
            try:
                t(d)
            except Exception as e:
                failed.append(t.__name__)
                log = os.path.join(d, 'log')
                print(f'FAIL {t.__name__}: {e!r}\n' + (open(log).read()[-3000:] if os.path.exists(log) else ''))
            finally:
                for r in started:  # or it would go on calling a port that others get later
                    if r.d == d and r.p.poll() is None:
                        r.p.kill()
                        r.p.wait()
    ts = [threading.Thread(target=one, args=(t,)) for t in tests]
    [t.start() for t in ts]
    [t.join() for t in ts]
    if failed:
        sys.stdout.flush()
        os._exit(1)
    print(f'ok {name} ({checks[0]} checks)')
