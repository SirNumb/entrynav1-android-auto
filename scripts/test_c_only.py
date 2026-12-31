import glob, os, socket, subprocess, sys
AA = r'd:\Projects\AI_Idrive\entrynav1\aa'
ZIG = r'd:\Projects\AI_Idrive\entrynav1\tools\zig\zig.exe'
TARGET = ['-target', 'arm-linux-gnueabihf.2.15', '-mcpu=cortex_a9', '-mfpu=vfpv3-d16']
subprocess.run([ZIG, 'cc'] + TARGET + ['-O2', '-c', os.path.join(AA, 'en1_h264_stub.c'), '-o', os.path.join(AA, 'obj', 'core', 'en1_h264_stub.o')], check=True)
objs = []
for sub in ('mbedtls', 'nanopb', 'proto', 'core'):
    for o in sorted(glob.glob(os.path.join(AA, 'obj', sub, '**', '*.o'), recursive=True)):
        if 'en1_h264_dec' in o:
            continue
        objs.append(o)
rsp = os.path.join(AA, 'obj', 'c_only.rsp')
with open(rsp, 'w', encoding='utf-8') as f:
    for o in objs:
        f.write('"' + o.replace('\\', '/') + '"\n')
out = os.path.join(AA, 'en1_aa_c')
subprocess.run([ZIG, 'cc'] + TARGET + ['-s', '-Wl,--gc-sections', '-o', out, '@' + rsp, '-lpthread', '-ldl', '-lrt', '-lm'], check=True)
print('Built', out, os.path.getsize(out), 'bytes', flush=True)

data = open(out, 'rb').read()
s = socket.create_connection(('127.0.0.1', 9001), timeout=5)
s.sendall(f'PUT /tmp/en1_aa {len(data)}\n'.encode('utf-8'))
s.sendall(data)
print('PUT:', s.recv(1024).decode().strip(), flush=True)
s.close()
subprocess.run([r'd:\Projects\AI_Idrive\IDEmu\python\python.exe', '-X', 'utf8', r'd:\Projects\AI_Idrive\entrynav1\scripts\diag_aa.py'], check=False)
