"""Convert a tar archive to a Linux newc cpio.gz initramfs with a safe /init wrapper."""
import gzip, os, stat, sys, tarfile

def pad4(f, n):
    rem = (4 - (n % 4)) % 4
    if rem:
        f.write(b'\x00' * rem)

def write_newc(f, name, mode, data=b'', uid=0, gid=0, ino=1, nlink=1):
    name_b = name.encode('utf-8') + b'\x00'
    hdr = (
        f'070701'
        f'{ino:08x}{mode:08x}{uid:08x}{gid:08x}'
        f'{nlink:08x}{0:08x}{len(data):08x}'
        f'{0:08x}{0:08x}{0:08x}{0:08x}'
        f'{len(name_b):08x}{0:08x}'
    ).encode('ascii')
    f.write(hdr)
    f.write(name_b)
    pad4(f, len(hdr) + len(name_b))
    if data:
        f.write(data)
        pad4(f, len(data))

def convert(tar_path, out_gz, init_script=None):
    ino = 1
    seen = set()
    with tarfile.open(tar_path, 'r:*') as tf, gzip.open(out_gz, 'wb', compresslevel=1) as out:
        write_newc(out, '.', stat.S_IFDIR | 0o755, ino=ino); ino += 1
        seen.add('.')
        for m in tf.getmembers():
            name = m.name.lstrip('./')
            if not name or name in seen:
                continue
            if init_script is not None and name == 'init':
                continue
            seen.add(name)
            if m.isdir():
                write_newc(out, name, stat.S_IFDIR | (m.mode & 0o7777), uid=m.uid, gid=m.gid, ino=ino, nlink=2)
                ino += 1
            elif m.issym():
                data = m.linkname.encode('utf-8')
                write_newc(out, name, stat.S_IFLNK | 0o777, data=data, uid=m.uid, gid=m.gid, ino=ino)
                ino += 1
            elif m.islnk():
                # resolve hardlink inside tar
                tgt = m.linkname.lstrip('./')
                try:
                    tm = tf.getmember(m.linkname)
                    data = tf.extractfile(tm).read() if tm.isfile() else b''
                    write_newc(out, name, stat.S_IFREG | (tm.mode & 0o7777), data=data, uid=m.uid, gid=m.gid, ino=ino)
                    ino += 1
                except Exception:
                    pass
            elif m.isfile():
                data = tf.extractfile(m).read()
                write_newc(out, name, stat.S_IFREG | (m.mode & 0o7777), data=data, uid=m.uid, gid=m.gid, ino=ino)
                ino += 1
        if init_script is not None:
            for d in ('proc', 'sys', 'dev', 'tmp', 'mnt', 'run'):
                if d not in seen:
                    write_newc(out, d, stat.S_IFDIR | 0o755, ino=ino, nlink=2); ino += 1
            write_newc(out, 'init', stat.S_IFREG | 0o755, data=init_script.encode('utf-8'), ino=ino); ino += 1
        write_newc(out, 'TRAILER!!!', 0, ino=0)
    print(f'Wrote {out_gz} ({os.path.getsize(out_gz):,} bytes, {ino-1} entries)')

if __name__ == '__main__':
    init_sh = """#!/bin/busybox sh
/bin/busybox mount -t proc proc /proc
/bin/busybox mount -t sysfs sysfs /sys
/bin/busybox mount -t devtmpfs devtmpfs /dev
exec </dev/ttyAMA0 >/dev/ttyAMA0 2>&1
echo ""
echo "=============================================="
echo "ENTRYNAV1 WIND RIVER LINUX IN QEMU VIRT WORKS!"
echo "=============================================="
/bin/busybox uname -a
/bin/busybox head -n 12 /proc/cpuinfo
echo "--- GLIBC / LD ---"
/lib/libc.so.6 2>&1 | /bin/busybox head -n 5
echo "--- /bin/busybox --list | wc -l ---"
/bin/busybox --list | /bin/busybox wc -l
echo "--- /usr/bin count ---"
/bin/busybox ls /usr/bin | /bin/busybox wc -l
echo "BOOT_TEST_OK"
/bin/busybox poweroff -f
"""
    convert(
        r'd:\Projects\AI_Idrive\entrynav1\work\flsl\installer_fs.tar',
        r'd:\Projects\AI_Idrive\entrynav1\qemu\installer_initramfs.cpio.gz',
        init_script=init_sh,
    )
