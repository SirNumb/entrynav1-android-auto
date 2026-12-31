"""Build EntryNav1 RTX-accelerated rootfs (en1_rtx_rootfs.cpio.gz) using liben1gl.so
(forwards EGL/GLESv2 over /dev/ttyS0 straight to IDEmu/bin/glhost7.exe on the RTX 4060!),
libilmClient.so stub (no LayerManagerService needed!), and /dev/ttyS1 -> vmostctl input bridge."""
import glob, gzip, io, lzma, os, stat, tarfile
from ubireader.ubi import ubi as UBI
from ubireader.ubi_io import ubi_file, leb_virtual_file
from ubireader.ubifs import ubifs as UBIFS
from ubireader.ubifs.defines import UBIFS_ITYPE_DIR, UBIFS_ITYPE_REG, UBIFS_ITYPE_LNK
from ubireader.ubifs.output import process_reg_file
from ubireader.utils import guess_start_offset, guess_peb_size

def pad4(f, n):
    rem = (4 - (n % 4)) % 4
    if rem:
        f.write(b'\x00' * rem)

class CpioWriter:
    def __init__(self, out_path):
        self.f = gzip.open(out_path, 'wb', compresslevel=1) if out_path.endswith('.gz') else open(out_path, 'wb')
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
                if inum not in inodes: return
                inode = inodes[inum]
                rel = f'{rel_base}/{dent.name}' if rel_base else dent.name
                full = f'{prefix}/{rel}'.strip('/') if prefix else rel
                if any(full.startswith(sp) for sp in skip_prefixes): return
                ino = inode['ino']
                if dent.type == UBIFS_ITYPE_DIR:
                    cw.add(full, stat.S_IFDIR | (ino.mode & 0o7777), uid=ino.uid, gid=ino.gid, nlink=2)
                    total += 1
                    for ch in inode.get('dent', []): walk(ch, rel)
                elif dent.type == UBIFS_ITYPE_REG:
                    data = process_reg_file(fs, inode, full, inodes)
                    cw.add(full, stat.S_IFREG | (ino.mode & 0o7777), data=data, uid=ino.uid, gid=ino.gid)
                    total += 1
                elif dent.type == UBIFS_ITYPE_LNK:
                    tgt = ino.data if isinstance(ino.data, bytes) else ino.data.encode('utf-8')
                    cw.add(full, stat.S_IFLNK | 0o777, data=tgt, uid=ino.uid, gid=ino.gid)
                    total += 1
            for ch in root_ino.get('dent', []): walk(ch, '')
    ufile.close()
    print(f'  UBI {os.path.basename(ubi_path)} -> /{prefix} ({total} entries)')

def dump_tar_stream(tf, prefix, cw, skip_substrings=()):
    total = 0
    members = {m.name: m for m in tf.getmembers()}
    for m in members.values():
        name = m.name.lstrip('./')
        if not name or any(s in name for s in skip_substrings): continue
        full = f'{prefix}/{name}'.strip('/') if prefix else name
        if m.isdir(): cw.add(full, stat.S_IFDIR | (m.mode & 0o7777), uid=m.uid, gid=m.gid, nlink=2)
        elif m.issym(): cw.add(full, stat.S_IFLNK | 0o777, data=m.linkname.encode('utf-8'), uid=m.uid, gid=m.gid)
        elif m.islnk():
            tm = members.get(m.linkname)
            if tm and tm.isfile(): cw.add(full, stat.S_IFREG | (tm.mode & 0o7777), data=tf.extractfile(tm).read(), uid=m.uid, gid=m.gid)
        elif m.isfile(): cw.add(full, stat.S_IFREG | (m.mode & 0o7777), data=tf.extractfile(m).read(), uid=m.uid, gid=m.gid)
        total += 1
    return total

def dump_deb(deb_path, cw):
    with open(deb_path, 'rb') as f:
        assert f.read(8) == b'!<arch>\n'
        while True:
            hdr = f.read(60)
            if len(hdr) < 60: break
            name = hdr[:16].decode('ascii').strip().rstrip('/')
            size = int(hdr[48:58].decode('ascii').strip())
            data = f.read(size)
            if size % 2: f.read(1)
            if name.startswith('data.tar'):
                raw = gzip.decompress(data) if name.endswith('.gz') else lzma.decompress(data)
                with tarfile.open(fileobj=io.BytesIO(raw), mode='r:') as tf:
                    n = dump_tar_stream(tf, '', cw, skip_substrings=('usr/share/doc/', 'usr/share/man/', 'usr/share/lintian/'))
                print(f'  DEB {os.path.basename(deb_path)} ({n} entries)')
                return

if __name__ == '__main__':
    out_gz = r'd:\Projects\AI_Idrive\entrynav1\qemu\en1_rtx_rootfs.cpio'
    cw = CpioWriter(out_gz)
    cw.add('.', stat.S_IFDIR | 0o755, nlink=2)
    print('Building EntryNav1 RTX-accelerated rootfs...')
    dump_ubi(r'd:\Projects\AI_Idrive\entrynav1\work\evfs.ubi', '', cw)
    dump_ubi(r'd:\Projects\AI_Idrive\entrynav1\work\afs.ubi', 'opt', cw, skip_prefixes=('opt/speech/',))
    with tarfile.open(r'd:\Projects\AI_Idrive\entrynav1\work\entrynav.tar', 'r:') as tf:
        n = dump_tar_stream(tf, 'optmmc', cw, skip_substrings=('mapStyleDB_', 'speech/', 'nav/db/', 'saf36xxfwloader/', 'HifiTuner', 'dtuner/'))
        print(f'  TAR entrynav.tar -> /optmmc ({n} entries)')
    with tarfile.open(r'd:\Projects\AI_Idrive\entrynav1\work\hmi_data.tar', 'r:') as tf:
        n = dump_tar_stream(tf, 'mnt/loopback', cw, skip_substrings=('hmi/mini/', 'hmi/bmwi/'))
        print(f'  TAR hmi_data.tar -> /mnt/loopback ({n} entries)')

    # Keep only tiny Xvfb (713 KB) so unmodified libwal2d.so can create its X11 window
    for pat in ('xvfb_*.deb', 'libfontenc1_*.deb'):
        for deb in sorted(glob.glob(os.path.join(r'd:\Projects\AI_Idrive\entrynav1\debs', pat))):
            dump_deb(deb, cw)

    # Install virtio-mmio + virtio-console + virtio-net kernel modules (6.6.134-0-lts) + static en1_insmod + en1_devd
    cw.ensure_dirs('lib/modules/virtio')
    for ko in ('virtio.ko', 'virtio_ring.ko', 'virtio_mmio.ko', 'virtio_console.ko', 'failover.ko', 'net_failover.ko', 'virtio_net.ko'):
        kdata = open(os.path.join(r'd:\Projects\AI_Idrive\entrynav1\qemu\kmods', ko), 'rb').read()
        cw.add(f'lib/modules/virtio/{ko}', stat.S_IFREG | 0o644, data=kdata, overwrite=True)
    cw.ensure_dirs('sbin')
    insmod_b = open(r'd:\Projects\AI_Idrive\entrynav1\build\en1_insmod', 'rb').read()
    cw.add('sbin/en1_insmod', stat.S_IFREG | 0o755, data=insmod_b, overwrite=True)
    devd_b = open(r'd:\Projects\AI_Idrive\entrynav1\build\en1_devd', 'rb').read()
    cw.add('sbin/en1_devd', stat.S_IFREG | 0o755, data=devd_b, overwrite=True)

    # Original BMW text.db preserved intact (do NOT overwrite "BMW Services").
    # Install native Android Auto client + BMW menu launcher (triggers on Multimedia -> AUX front, state 1997)
    cw.ensure_dirs('usr/bin')
    cw.add('usr/bin/en1_aa', stat.S_IFREG | 0o755, data=open(r'd:\Projects\AI_Idrive\entrynav1\aa\en1_aa', 'rb').read(), overwrite=True)
    cw.add('usr/bin/en1_aa_menu', stat.S_IFREG | 0o755, data=open(r'd:\Projects\AI_Idrive\entrynav1\aa\en1_aa_menu', 'rb').read(), overwrite=True)

    # Install our direct vmostd MOST plugin as liben1most.so (keeps original dummyplugin intact as fallback!)
    cw.ensure_dirs('usr/lib/vmost/plugins')
    most_so = open(r'd:\Projects\AI_Idrive\entrynav1\build\liben1most.so', 'rb').read()
    cw.add('usr/lib/vmost/plugins/liben1most.so', stat.S_IFREG | 0o755, data=most_so, overwrite=True)
    cw.add('usr/lib/vmost/plugins/liben1most.so.1', stat.S_IFLNK | 0o777, data=b'liben1most.so', overwrite=True)
    cw.add('usr/lib/vmost/plugins/liben1most.so.1.5.8', stat.S_IFLNK | 0o777, data=b'liben1most.so', overwrite=True)

    # Install our RTX-4060 GLES2 bridge & multi-surface ILM shim in /usr/lib/en1_rtx/
    cw.ensure_dirs('usr/lib/en1_rtx')
    gl_so = open(r'd:\Projects\AI_Idrive\entrynav1\build\liben1gl.so', 'rb').read()
    ilm_so = open(r'd:\Projects\AI_Idrive\entrynav1\build\libilmClient.so', 'rb').read()
    cw.add('usr/lib/en1_rtx/liben1gl.so', stat.S_IFREG | 0o755, data=gl_so, overwrite=True)
    cw.add('usr/lib/en1_rtx/libEGL.so', stat.S_IFLNK | 0o777, data=b'liben1gl.so', overwrite=True)
    cw.add('usr/lib/en1_rtx/libGLESv2.so', stat.S_IFLNK | 0o777, data=b'liben1gl.so', overwrite=True)
    cw.add('usr/lib/en1_rtx/libilmClient.so', stat.S_IFREG | 0o755, data=ilm_so, overwrite=True)

    # vmostd config loading our liben1most.so plugin directly
    vmost_dummy = b"""[VMOSTD]
LogLevels=MEWC
PluginsDir=/usr/lib/vmost/plugins
MostPlugin=en1most
CmdiPlugin=dummy
InterfacePlugin=sockstream
EnableDecentralRegistry=true
EnableSendingOfCompleteRegistry=true
EnableFunctionBasedFiltering=false
[LOGGING]
LogFiles=/tmp/vmostd.log
"""
    cw.ensure_dirs('etc')
    cw.add('etc/vmostd.conf', stat.S_IFREG | 0o644, data=vmost_dummy, overwrite=True)

    init_sh = """#!/bin/sh
export PATH=/bin:/sbin:/usr/bin:/usr/sbin
mount -t proc proc /proc
mount -t sysfs sysfs /sys
mount -t devtmpfs devtmpfs /dev
mount -t tmpfs tmpfs /tmp
mount -t tmpfs tmpfs /run
mkdir -p /var/log /var/run /var/tmp /dev/shm /dev/pts /mnt/data /run/dbus /tmp/.X11-unix /var/log/dlt-trace /etc/dlt /var/opt/hmi/data/rw /var/opt/hmi/data/ro
chmod 1777 /tmp /tmp/.X11-unix
mount -t tmpfs tmpfs /dev/shm
mount -t devpts devpts /dev/pts
echo "127.0.0.1 localhost" > /etc/hosts
ifconfig lo 127.0.0.1 up 2>/dev/null || true
exec </dev/ttyAMA0 >/dev/ttyAMA0 2>&1

echo "[en1] loading virtio-serial and virtio-net modules..."
/sbin/en1_insmod /lib/modules/virtio/virtio.ko
/sbin/en1_insmod /lib/modules/virtio/virtio_ring.ko
/sbin/en1_insmod /lib/modules/virtio/virtio_mmio.ko
/sbin/en1_insmod /lib/modules/virtio/virtio_console.ko
/sbin/en1_insmod /lib/modules/virtio/failover.ko
/sbin/en1_insmod /lib/modules/virtio/net_failover.ko
/sbin/en1_insmod /lib/modules/virtio/virtio_net.ko
sleep 1
GL_DEV=/dev/vport0p1
INP_DEV=/dev/vport0p2
GL2_DEV=/dev/vport0p3
CTL_DEV=/dev/vport0p4
DEV_DEV=/dev/vport0p5
AA_DEV=/dev/vport0p6
for p in /sys/class/virtio-ports/*; do
  [ -e "$p/name" ] || continue
  n=$(cat "$p/name" 2>/dev/null || true)
  b=$(basename "$p")
  echo "[en1] virtio-port $b -> $n"
  [ "$n" = "en1.gl" ] && GL_DEV="/dev/$b"
  [ "$n" = "en1.inp" ] && INP_DEV="/dev/$b"
  [ "$n" = "en1.gl2" ] && GL2_DEV="/dev/$b"
  [ "$n" = "en1.ctl" ] && CTL_DEV="/dev/$b"
  [ "$n" = "en1.dev" ] && DEV_DEV="/dev/$b"
  [ "$n" = "en1.aa" ] && AA_DEV="/dev/$b"
done

# Start hot-reload dev daemon on virtio-serial en1.dev (bridged to host 127.0.0.1:9001)
/sbin/en1_devd --dev "$DEV_DEV" > /tmp/devd.log 2>&1 &

# Default environment for native dev apps (isolated GL2 context + real ilm_* layer switch)
cat > /etc/en1_dev_env <<EOF
export EN1_GL_DEV="$GL2_DEV"
export EN1_ILM_CTL="$CTL_DEV"
export EN1_AA_DEV="$AA_DEV"
export EN1_ROLE=app
export EN1_W=800
export EN1_H=480
export LD_LIBRARY_PATH=/usr/lib/en1_rtx:/opt/system/lib:/opt/media/lib:/opt/hmi/lib:/optmmc/hmi/lib:/optmmc/hbshare/lib:/usr/lib:/lib
EOF
chmod 644 /etc/en1_dev_env

echo "[en1] starting dlt-daemon, dbus-daemon, vmostd (with liben1most on $INP_DEV)..."
/usr/bin/dlt-daemon > /tmp/dltd.log 2>&1 &
sleep 0.5
/bin/dbus-daemon --system --fork --nopidfile 2>&1 || true
rm -f /run/vmost_sockstream /tmp/vmost_sockstream
EN1_INP_DEV="$INP_DEV" /usr/bin/vmostd > /tmp/vmostd_out.log 2>&1 &
sleep 1

echo "[en1] starting Xvfb :0 (for wal2d X11 window)..."
chmod 755 /usr/bin/Xvfb
/usr/bin/Xvfb :0 -screen 0 800x480x24 -ac -nolisten tcp > /tmp/xvfb.log 2>&1 &
sleep 1

echo "[en1] starting HmiMain3D -> glhost7 (RTX 4060 via $GL_DEV)..."
LP=/usr/lib/en1_rtx:/opt/system/lib:/opt/media/lib:/opt/hmi/lib:/optmmc/hmi/lib:/optmmc/hbshare/lib:/usr/lib:/lib
DISPLAY=:0.0 \
EN1_GL_DEV="$GL_DEV" \
EN1_ROLE=hmi \
EN1_W=800 \
EN1_H=480 \
LD_LIBRARY_PATH=$LP \
  /optmmc/hmi/bin/HmiMain3D > /tmp/hmi.log 2>&1 &
HMI_PID=$!
echo "[en1] HmiMain3D pid=$HMI_PID"
echo "[en1] starting Android Auto BMW menu launcher (Multimedia -> AUX front, state 1997)..."
. /etc/en1_dev_env
/usr/bin/en1_aa_menu --aux --daemon /tmp/en1_aa_menu.pid /tmp/en1_aa_menu.log

# Keep init alive forever (or interactive shell on ttyAMA0)
exec /bin/sh
"""
    cw.add('init', stat.S_IFREG | 0o755, data=init_sh.encode('utf-8'), overwrite=True)
    cw.close()
    print(f'Wrote {out_gz} ({os.path.getsize(out_gz):,} bytes, {cw.count} entries)')
