"""en1_aa.sh with a stand-in for the program. Usage: test_script.py <en1_aa.sh>"""
import os, shutil, signal, subprocess, sys, tempfile, threading, time

SRC, checks, failed = os.path.abspath(sys.argv[1]), 0, []


def check(c, what):
    global checks
    checks += 1
    if not c:
        raise AssertionError(what)


class Box:
    """A folder with the script and a program that does what `body` says."""
    def __init__(self, d, body):
        self.d = os.path.join(d, 'with space')
        os.mkdir(self.d)
        shutil.copy(SRC, self.d)
        self.sh = os.path.join(self.d, 'en1_aa.sh')
        os.chmod(self.sh, 0o644)  # as after a copy from a PC
        b = os.path.join(self.d, 'en1_aa_hw')
        with open(b, 'w') as f:
            f.write(f'#!/bin/sh\necho "$@" >> "{d}/calls"\n{body}\n')
        os.chmod(b, 0o755)
        self.calls = os.path.join(d, 'calls')
        self.env = dict(os.environ, EN1_AA_RUN=os.path.join(d, 'run'), EN1_AA_PID=os.path.join(d, 'pid'), EN1_AA_GOOD_AFTER='3')
        self.log = os.path.join(d, 'run', 'en1_aa.log')
        self.boots = os.path.join(self.d, 'en1_aa.boots')

    def do(self, *a):
        r = subprocess.run(['dash', self.sh, *a], env=self.env, capture_output=True, text=True, timeout=20)
        return r.returncode, r.stdout.strip() + r.stderr.strip()

    def started(self):
        return len(open(self.calls).read().splitlines()) if os.path.exists(self.calls) else 0

    def pid(self):
        return int(open(self.env['EN1_AA_PID']).read())

    def cold_start(self):
        """The unit loses power: everything is killed, /tmp is empty afterwards."""
        subprocess.run(['pkill', '-9', '-f', self.d])
        shutil.rmtree(self.env['EN1_AA_RUN'], ignore_errors=True)
        if os.path.exists(self.env['EN1_AA_PID']):
            os.unlink(self.env['EN1_AA_PID'])


def wait(f, t):
    end = time.monotonic() + t
    while time.monotonic() < end:
        if f():
            return True
        time.sleep(0.1)
    return False


def t_normal(d):
    b = Box(d, 'exec sleep 100')
    check(b.do('start') == (0, 'started'), 'start')
    check(wait(lambda: b.started() == 1, 3), 'not started')
    check(b.do('status')[1] == 'running', 'status')
    check(open(b.calls).read().strip() == '--usb --reconnect --background', 'options')
    check(b.do('start') == (0, 'already running') and b.started() == 1, 'started twice')
    t0 = time.monotonic()
    check(b.do('stop') == (0, 'stopped') and time.monotonic() - t0 < 5, 'stop')
    time.sleep(1.5)
    check(b.do('status')[1] == 'not running', 'status after stop')
    check(b.started() == 1 and not os.path.exists(b.env['EN1_AA_PID']), 'came back after stop')
    check(b.do('stop')[0] == 0 and b.do('bogus')[0] == 2, 'stop twice, wrong word')


def t_stubborn(d):
    """Does not react to TERM."""
    b = Box(d, 'trap "" TERM\nwhile :; do sleep 1; done')
    b.do('start')
    wait(lambda: os.path.exists(b.env['EN1_AA_PID']), 3)
    p = b.pid()
    b.do('stop')
    time.sleep(0.5)
    check(not os.path.exists(f'/proc/{p}') or 'Z' in open(f'/proc/{p}/stat').read().split()[2], 'still running')


def t_crash(d):
    """Crashes at once: four starts, then rest."""
    b = Box(d, 'kill -SEGV $$')
    b.do('start')
    check(wait(lambda: 'giving up' in open(b.log).read(), 25), 'does not give up')
    time.sleep(2)
    check(b.started() == 4, f'{b.started()} starts')


def t_slow_crash(d, t='1.5'):
    """Crashes a bit before the time of a good boot, four times. Together they last longer, that does not count."""
    b = Box(d, f'sleep {t}; kill -SEGV $$')
    b.do('boot')
    check(wait(lambda: 'giving up' in open(b.log).read(), 40), 'does not give up')
    check(os.path.exists(b.boots), f'counted as a good boot, {t} s')


def t_late_crash(d):
    t_slow_crash(d, '2.5')  # in the last second


def t_ends(d):
    """Ends on its own: no new start, and no bad boot."""
    b = Box(d, 'exit 2')
    b.do('boot')
    check(wait(lambda: os.path.exists(b.log) and 'ended (2)' in open(b.log).read(), 4), 'log')
    time.sleep(1.5)
    check(b.started() == 1 and not os.path.exists(b.boots), 'started again')


def t_boot(d):
    """The unit restarts each time shortly after the start: locked after three. By hand it works again."""
    b = Box(d, 'exec sleep 100')
    for i in range(3):
        check(b.do('boot')[0] == 0, f'boot {i}')
        check(wait(lambda: b.started() == i + 1, 3), 'not started')
        b.cold_start()
    check(b.do('boot')[0] == 1 and b.started() == 3, 'not locked')
    check('locked' in b.do('status')[1], 'status')
    check(b.do('start')[0] == 0, 'by hand')
    b.do('stop')
    # A good boot clears the count.
    b.do('boot')
    check(wait(lambda: not os.path.exists(b.boots), 8), 'count not cleared')
    b.do('stop')


def t_log(d):
    """The log stays small, settings are read, a read-only folder means no start with the car."""
    b = Box(d, 'exec sleep 100')
    with open(os.path.join(b.d, 'en1_aa.conf'), 'w') as f:
        f.write('ARGS="--tcp 1.2.3.4:5"\nMAX_BOOTS=0\n')
    check(b.do('boot')[0] == 1 and b.started() == 0, 'settings not read')
    b.do('start')
    check(wait(lambda: b.started() == 1, 3) and '--tcp 1.2.3.4:5' in open(b.calls).read(), 'options')
    check(os.stat(os.path.join(d, 'run')).st_mode & 0o777 == 0o700, 'folder can be read by others')
    b.do('stop')
    b.env['EN1_AA_KEEP'] = '/proc'
    with open(os.path.join(b.d, 'en1_aa.conf'), 'w') as f:
        f.write('')
    check(b.do('boot')[0] == 1 and b.started() == 1, 'started without the guard')


def one(t):
    with tempfile.TemporaryDirectory(prefix='en1s') as d:
        try:
            t(d)
        except Exception as e:
            failed.append(t)
            print(f'FAIL {t.__name__}: {e!r}')
        finally:
            subprocess.run(['pkill', '-9', '-f', d])


ts = [threading.Thread(target=one, args=(t,)) for t in (t_normal, t_stubborn, t_crash, t_slow_crash, t_late_crash, t_ends, t_boot, t_log)]
[t.start() for t in ts]
[t.join() for t in ts]
if failed:
    sys.exit(1)
print(f'ok start script ({checks} checks)')
