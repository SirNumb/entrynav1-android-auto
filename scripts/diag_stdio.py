"""Diagnostic boot of en1_rtx_rootfs.cpio.gz with paced PL011 writes."""
import os
import subprocess
import sys
import threading
import time

sys.path.insert(0, r'd:\Projects\AI_Idrive\IDEmu')
from idemu import ipc

run_dir = r'd:\Projects\AI_Idrive\entrynav1\qemu\diag_stdio'
os.makedirs(run_dir, exist_ok=True)
gl_port = ipc.free_port()
inp_port = ipc.free_port()
gsock = f'127.0.0.1:{gl_port}'

genv = dict(os.environ)
genv['PATH'] = r'd:\Projects\AI_Idrive\IDEmu\bin' + os.pathsep + genv.get('PATH', '')
genv['GLHOST7_VERBOSE'] = '1'
gl_log = open(os.path.join(run_dir, 'glhost7.log'), 'wb')
gl = subprocess.Popen(
    [r'd:\Projects\AI_Idrive\IDEmu\bin\glhost7.exe', gsock, run_dir],
    stdout=gl_log, stderr=gl_log, env=genv,
)

cmd = [
    r'd:\Projects\AI_Idrive\IDEmu\bin\qemu-system-arm.exe',
    '-machine', 'virt', '-cpu', 'cortex-a15', '-m', '3072M',
    '-net', 'none', '-display', 'none', '-no-reboot',
    '-kernel', r'd:\Projects\AI_Idrive\entrynav1\qemu\vmlinuz-lts',
    '-initrd', r'd:\Projects\AI_Idrive\entrynav1\qemu\en1_rtx_rootfs.cpio.gz',
    '-append', 'console=ttyAMA0 rdinit=/init quiet',
    '-serial', 'stdio',
    '-chardev', f'socket,id=gl,host=127.0.0.1,port={gl_port},server=on,wait=off,nodelay=on',
    '-device', 'pci-serial,chardev=gl',
    '-chardev', f'socket,id=inp,host=127.0.0.1,port={inp_port},server=on,wait=off,nodelay=on',
    '-device', 'pci-serial,chardev=inp',
]
q = subprocess.Popen(cmd, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, bufsize=0)

out_buf = bytearray()
prompt_seen = threading.Event()
def reader():
    while True:
        chunk = q.stdout.read(1)
        if not chunk:
            break
        out_buf.extend(chunk)
        sys.stdout.buffer.write(chunk)
        sys.stdout.buffer.flush()
        if b'/ # ' in out_buf:
            prompt_seen.set()

t = threading.Thread(target=reader, daemon=True)
t.start()

def send_slow(line, wait=2.5):
    data = (line + '\n').encode('ascii')
    for i in range(0, len(data), 4):
        q.stdin.write(data[i:i+4])
        q.stdin.flush()
        time.sleep(0.02)
    time.sleep(wait)

try:
    if prompt_seen.wait(timeout=90):
        time.sleep(3)
        cmds = [
            ('cat /proc/tty/driver/serial', 2.0),
            ('dmesg | grep -iE "tty|pci|8250|serial"', 2.0),
            ('ps w', 2.0),
            ('cat /tmp/hmi.log', 2.0),
            ('cat /tmp/xvfb.log', 1.5),
            ('cat /tmp/vmostd_out.log', 1.5),
            ('tail -n 20 /tmp/vmostd.log', 1.5),
            ('vmostctl --help', 2.0),
            ('vmostctl list-fblock', 2.0),
            ('ls -la /tmp', 1.5),
            ('dlt-receive -o /tmp/r.dlt 127.0.0.1 &', 0.5),
            ('sleep 3; kill $!', 4.0),
            ('strings /tmp/r.dlt | grep -iE "gl|egl|ilm|wal|err|fail|vmost|hmi|surface|swap|shader|program|visual" | tail -n 80', 4.0),
        ]
        for c, w in cmds:
            send_slow(c, w)
        time.sleep(2)
    else:
        print('\n[!] Prompt not seen within 90s', flush=True)
finally:
    q.terminate()
    gl.terminate()
    try: q.wait(timeout=3)
    except Exception: q.kill()
    try: gl.wait(timeout=3)
    except Exception: gl.kill()
    gl_log.close()

print('\n=== GLHOST7 LOG ===')
print(open(os.path.join(run_dir, 'glhost7.log'), 'rb').read().decode('utf-8', 'replace'))
