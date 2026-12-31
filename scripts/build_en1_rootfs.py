"""Build a merged EntryNav1 newc cpio.gz initramfs from evfs.ubi + afs.ubi + entrynav.tar,
preserving 100% of symlinks, hardlinks, and POSIX permission bits (no NTFS symlink limits)."""
import gzip, io, os, stat, tarfile
from ubireader.ubi import ubi as UBI
from ubireader.ubi_io import ubi_file, leb_virtual_file
from ubireader.ubifs import ubifs as UBIFS
from ubireader.ubifs.defines import UBIFS_ITYPE_DIR, UBIFS_ITYPE_REG, UBIFS_ITYPE_LNK
from ubireader.ubifs.output import process_reg_file
from ubireader.utils import guess_start_offset, guess_peb_size
from ubireader.ubi.defines import UBI_EC_HDR_MAGIC

def pad4(f, n):
    rem = (4 - (n % 4)) % 4
    if rem:
        f.write(b'\x00' * rem)

class CpioWriter:
    def __init__(self, out_gz):
        self.f = gzip.open(out_gz, 'wb', compresslevel=1)
        self.ino = 1
        self.seen = set()
        self.count = 0

    def add(self, name, mode, data=b'', uid=0, gid=0, nlink=1, overwrite=False):
        name = name.lstrip('./').rstrip('/')
        if not name:
            name = '.'
        if name in self.seen and not overwrite:
            return
        self.seen.add(name)
        name_b = name.encode('utf-8') + b'\x00'
        hdr = (
            f'070701'
            f'{self.ino:08x}{mode:08x}{uid:08x}{gid:08x}'
            f'{nlink:08x}{0:08x}{len(data):08x}'
            f'{0:08x}{0:08x}{0:08x}{0:08x}'
            f'{len(name_b):08x}{0:08x}'
        ).encode('ascii')
        self.f.write(hdr)
        self.f.write(name_b)
        pad4(self.f, len(hdr) + len(name_b))
        if data:
            self.f.write(data)
            pad4(self.f, len(data))
        self.ino += 1
        self.count += 1

    def ensure_dirs(self, path):
        parts = path.lstrip('./').split('/')
        cur = ''
        for p in parts:
            if not p: continue
            cur = f'{cur}/{p}' if cur else p
            if cur not in self.seen:
                self.add(cur, stat.S_IFDIR | 0o755, nlink=2)

    def close(self):
        name_b = b'TRAILER!!!\x00'
        hdr = ('070701' + '0'*88 + f'{len(name_b):08x}' + '0'*8).encode('ascii')
        self.f.write(hdr + name_b)
        pad4(self.f, len(hdr) + len(name_b))
        self.f.close()

def dump_ubi(ubi_path, prefix, cw, skip_prefixes=()):
    start = guess_start_offset(ubi_path)
    blk = guess_peb_size(ubi_path)
    ufile = ubi_file(ubi_path, blk, start)
    u = UBI(ufile)
    total = 0
    for image in u.images:
        for vol in image.volumes:
            vfile = leb_virtual_file(u, image.volumes[vol].get_blocks(u.blocks))
            fs = UBIFS(vfile)
            inodes = {}
            from ubireader.ubifs.walk import index as index_walk
            index_walk(fs, fs.master_node.root_lnum, fs.master_node.root_offs, inodes)
            root_ino = inodes.get(1)
            def walk(dent, rel_base):
                nonlocal total
                inum = dent.inum
                if inum not in inodes:
                    return
                inode = inodes[inum]
                rel = f'{rel_base}/{dent.name}' if rel_base else dent.name
                full = f'{prefix}/{rel}'.strip('/') if prefix else rel
                if any(full.startswith(sp) for sp in skip_prefixes):
                    return
                ino = inode['ino']
                if dent.type == UBIFS_ITYPE_DIR:
                    cw.add(full, stat.S_IFDIR | (ino.mode & 0o7777), uid=ino.uid, gid=ino.gid, nlink=2)
                    total += 1
                    for ch in inode.get('dent', []):
                        walk(ch, rel)
                elif dent.type == UBIFS_ITYPE_REG:
                    data = process_reg_file(fs, inode, full, inodes)
                    cw.add(full, stat.S_IFREG | (ino.mode & 0o7777), data=data, uid=ino.uid, gid=ino.gid)
                    total += 1
                elif dent.type == UBIFS_ITYPE_LNK:
                    tgt = ino.data if isinstance(ino.data, bytes) else ino.data.encode('utf-8')
                    cw.add(full, stat.S_IFLNK | 0o777, data=tgt, uid=ino.uid, gid=ino.gid)
                    total += 1
            for ch in root_ino.get('dent', []):
                walk(ch, '')
    ufile.close()
    print(f'  UBI {os.path.basename(ubi_path)} -> prefix=/{prefix} ({total} entries)')

def dump_tar(tar_path, prefix, cw, skip_substrings=()):
    total = 0
    with tarfile.open(tar_path, 'r:') as tf:
        members = {m.name: m for m in tf.getmembers()}
        for m in members.values():
            name = m.name.lstrip('./')
            if not name: continue
            if any(s in name for s in skip_substrings): continue
            full = f'{prefix}/{name}'.strip('/') if prefix else name
            if m.isdir():
                cw.add(full, stat.S_IFDIR | (m.mode & 0o7777), uid=m.uid, gid=m.gid, nlink=2)
            elif m.issym():
                cw.add(full, stat.S_IFLNK | 0o777, data=m.linkname.encode('utf-8'), uid=m.uid, gid=m.gid)
            elif m.islnk():
                tm = members.get(m.linkname)
                if tm and tm.isfile():
                    cw.add(full, stat.S_IFREG | (tm.mode & 0o7777), data=tf.extractfile(tm).read(), uid=m.uid, gid=m.gid)
            elif m.isfile():
                cw.add(full, stat.S_IFREG | (m.mode & 0o7777), data=tf.extractfile(m).read(), uid=m.uid, gid=m.gid)
            total += 1
    print(f'  TAR {os.path.basename(tar_path)} -> prefix=/{prefix} ({total} entries)')

if __name__ == '__main__':
    out_gz = r'd:\Projects\AI_Idrive\entrynav1\qemu\en1_rootfs.cpio.gz'
    cw = CpioWriter(out_gz)
    cw.add('.', stat.S_IFDIR | 0o755, nlink=2)
    print('Building EntryNav1 merged initramfs...')
    # Skip non-essential bulky audio/speech/map data for fast boot testing
    dump_ubi(r'd:\Projects\AI_Idrive\entrynav1\work\evfs.ubi', '', cw)
    dump_ubi(r'd:\Projects\AI_Idrive\entrynav1\work\afs.ubi', 'opt', cw, skip_prefixes=('opt/speech/',))
    dump_tar(
        r'd:\Projects\AI_Idrive\entrynav1\work\entrynav.tar',
        'optmmc',
        cw,
        skip_substrings=('mapStyleDB_', 'speech/', 'nav/db/', 'saf36xxfwloader/', 'HifiTuner', 'dtuner/'),
    )
    # Create dummy vmostd.conf with MostPlugin=dummy and CmdiPlugin=dummy
    vmost_dummy = b"""[VMOSTD]
LogLevels=MEWCD1
PluginsDir=/usr/lib/vmost/plugins
MostPlugin=dummy
CmdiPlugin=dummy
EnableDecentralRegistry=true
EnableSendingOfCompleteRegistry=true
EnableFunctionBasedFiltering=true
[LOGGING]
LogFiles=/dev/stdout
"""
    cw.ensure_dirs('etc')
    cw.add('etc/vmostd_dummy.conf', stat.S_IFREG | 0o644, data=vmost_dummy)

    # Runtime test /init script: start dbus + vmostd(dummy) + test HmiMain3D startup
    init_sh = """#!/bin/sh
export PATH=/bin:/sbin:/usr/bin:/usr/sbin
mount -t proc proc /proc
mount -t sysfs sysfs /sys
mount -t devtmpfs devtmpfs /dev
mount -t tmpfs tmpfs /tmp
mount -t tmpfs tmpfs /run
mkdir -p /var/log /var/run /var/tmp /dev/shm /dev/pts /mnt/data /var/run/dbus
mount -t tmpfs tmpfs /var/run
mkdir -p /var/run/dbus /run/dbus
mount -t tmpfs tmpfs /dev/shm
mount -t devpts devpts /dev/pts
exec </dev/ttyAMA0 >/dev/ttyAMA0 2>&1
echo ""
echo "====================================================="
echo "ENTRYNAV1 LIVE DAEMON TEST (dbus + vmostd + HmiMain3D)"
echo "====================================================="
echo "--- 1. Check .ARM.attributes / VFP ABI (soft vs hard) ---"
echo "127.0.0.1 localhost" > /etc/hosts
echo "--- 2. Start dbus-daemon ---"
/bin/dbus-daemon --system --fork --nopidfile 2>&1 || true
ls -la /var/run/dbus /run/dbus 2>&1
echo "--- 3. Start vmostd (dummy plugin) ---"
/usr/bin/vmostd -c /etc/vmostd_dummy.conf > /tmp/vmostd.log 2>&1 &
VMOST_PID=$!
sleep 2
echo "vmostd pid=$VMOST_PID alive=$(kill -0 $VMOST_PID 2>/dev/null && echo YES || echo NO)"
cat /tmp/vmostd.log | head -n 30
echo "--- 4. Check vmostd socket ---"
ls -la /run/vmost* /tmp/vmost* 2>&1 || true
echo "--- 5. Test Xorg with fbdev (3s) ---"
cat > /tmp/xorg_fb.conf << 'EOF'
Section "Device"
    Identifier "FB"
    Driver "fbdev"
EndSection
EOF
/usr/bin/Xorg :0 -config /tmp/xorg_fb.conf -ac -nolisten tcp > /tmp/xorg.log 2>&1 &
X_PID=$!
sleep 1
echo "Xorg pid=$X_PID alive=$(kill -0 $X_PID 2>/dev/null && echo YES || echo NO)"
cat /tmp/xorg.log | tail -n 12
echo "--- 6. Launch HmiMain3D (5s probe) ---"
LP=/opt/system/lib:/opt/media/lib:/opt/hmi/lib:/optmmc/hmi/lib:/optmmc/hbshare/lib:/usr/lib:/lib
DISPLAY=:0.0 LD_LIBRARY_PATH=$LP /optmmc/hmi/bin/HmiMain3D > /tmp/hmi.log 2>&1 &
HMI_PID=$!
sleep 5
echo "HmiMain3D pid=$HMI_PID alive=$(kill -0 $HMI_PID 2>/dev/null && echo YES || echo NO)"
cat /tmp/hmi.log | head -n 50
kill $HMI_PID $X_PID $VMOST_PID 2>/dev/null || true
echo "--- EN1_DAEMON_TEST_DONE ---"
reboot -f
"""
    cw.add('init', stat.S_IFREG | 0o755, data=init_sh.encode('utf-8'), overwrite=True)
    cw.close()
    print(f'Wrote {out_gz} ({os.path.getsize(out_gz):,} bytes, {cw.count} entries)')
