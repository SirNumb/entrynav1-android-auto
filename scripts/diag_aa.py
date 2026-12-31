import socket, sys, subprocess
ADB = r'C:\Program Files (x86)\ADB and Fastboot++\adb.exe'
subprocess.run([ADB, 'start-server'], check=True)
subprocess.run([ADB, 'forward', 'tcp:5277', 'tcp:5277'], check=True)
s = socket.create_connection(('127.0.0.1', 9001), timeout=5)
s.settimeout(20)
cmd = 'RUN . /etc/en1_dev_env; echo AA_DEV=$EN1_AA_DEV; ls -la /dev/vport* /tmp/en1_aa; EN1_AA_DUMP_H264=/tmp/aa.h264 /tmp/en1_aa --dev "$EN1_AA_DEV" --seconds 12\n'
s.sendall(cmd.encode('utf-8'))
acc = ''
while True:
    try:
        d = s.recv(4096)
    except socket.timeout:
        break
    if not d:
        break
    t = d.decode('utf-8', 'replace')
    acc += t; sys.stdout.write(t); sys.stdout.flush()
    if '[exit=' in acc and acc.endswith('\n'):
        break
s.close()
