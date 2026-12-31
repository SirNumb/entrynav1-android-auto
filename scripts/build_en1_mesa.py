"""Build EntryNav1 QEMU rootfs with Ubuntu 12.04 Precise armhf Mesa 8.0.4 + Xvfb overlay."""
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
    print(f'  UBI {os.path.basename(ubi_path)} -> /{prefix} ({total} entries)')

def dump_tar_stream(tf, prefix, cw, skip_substrings=()):
    total = 0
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
                if name.endswith('.gz'):
                    raw = gzip.decompress(data)
                elif name.endswith('.lzma'):
                    raw = lzma.decompress(data, format=lzma.FORMAT_ALONE)
                elif name.endswith('.xz'):
                    raw = lzma.decompress(data, format=lzma.FORMAT_XZ)
                else:
                    raw = data
                with tarfile.open(fileobj=io.BytesIO(raw), mode='r:') as tf:
                    n = dump_tar_stream(tf, '', cw, skip_substrings=('usr/share/doc/', 'usr/share/man/', 'usr/share/lintian/'))
                print(f'  DEB {os.path.basename(deb_path)} ({n} entries)')
                return

if __name__ == '__main__':
    out_gz = r'd:\Projects\AI_Idrive\entrynav1\qemu\en1_mesa_rootfs.cpio.gz'
    cw = CpioWriter(out_gz)
    cw.add('.', stat.S_IFDIR | 0o755, nlink=2)
    print('Building EntryNav1 + Mesa 8.0.4 + Xvfb initramfs...')
    # Put Mesa/Xvfb debs FIRST so overwrite=False gives them precedence when needed,
    # while keeping EntryNav1 original files intact outside mesa_override!
    dump_ubi(r'd:\Projects\AI_Idrive\entrynav1\work\evfs.ubi', '', cw)
    dump_ubi(r'd:\Projects\AI_Idrive\entrynav1\work\afs.ubi', 'opt', cw, skip_prefixes=('opt/speech/',))
    with tarfile.open(r'd:\Projects\AI_Idrive\entrynav1\work\entrynav.tar', 'r:') as tf:
        n = dump_tar_stream(tf, 'optmmc', cw, skip_substrings=('mapStyleDB_', 'speech/', 'nav/db/', 'saf36xxfwloader/', 'HifiTuner', 'dtuner/'))
        print(f'  TAR entrynav.tar -> /optmmc ({n} entries)')
    with tarfile.open(r'd:\Projects\AI_Idrive\entrynav1\work\hmi_data.tar', 'r:') as tf:
        n = dump_tar_stream(tf, 'mnt/loopback', cw, skip_substrings=('hmi/mini/', 'hmi/bmwi/'))
        print(f'  TAR hmi_data.tar -> /mnt/loopback ({n} entries)')

    # Overlay Precise armhf Mesa 8.0.4 + Xvfb + deps
    for deb in sorted(glob.glob(r'd:\Projects\AI_Idrive\entrynav1\debs\*.deb')):
        dump_deb(deb, cw)

    # Create /usr/lib/mesa_override with unversioned libEGL.so and libGLESv2.so pointing to Mesa!
    cw.ensure_dirs('usr/lib/mesa_override')
    cw.add('usr/lib/mesa_override/libEGL.so', stat.S_IFLNK | 0o777, data=b'/usr/lib/arm-linux-gnueabihf/mesa-egl/libEGL.so.1')
    cw.add('usr/lib/mesa_override/libGLESv2.so', stat.S_IFLNK | 0o777, data=b'/usr/lib/arm-linux-gnueabihf/mesa-egl/libGLESv2.so.2')

    # Overwrite /etc/vmostd.conf with dummyplugin so vmostd runs with no physical MOST hardware!
    vmost_dummy = b"""[VMOSTD]
LogLevels=MEWCD1
PluginsDir=/usr/lib/vmost/plugins
MostPlugin=dummyplugin
CmdiPlugin=dummy
InterfacePlugin=sockstream
EnableDecentralRegistry=true
EnableSendingOfCompleteRegistry=true
EnableFunctionBasedFiltering=true
[LOGGING]
LogFiles=/tmp/vmostd.log
"""
    cw.ensure_dirs('etc')
    cw.add('etc/vmostd.conf', stat.S_IFREG | 0o644, data=vmost_dummy, overwrite=True)

    # Standard GLSL ES 2.0 shaders for LayerManager libTegra2Renderer.so on Mesa 8.0.4
    # Note: aPosition in LayerManager 0.9.8 is normalized [0..1, 0..1]; map to full NDC [-1..1, -1..1]
    cw.ensure_dirs('usr/local/lib/layermanager/renderer')
    lm_vert = b"""attribute vec4 aPosition;
attribute vec2 aTexCoords;
uniform mat4 uMatrix;
uniform vec2 uTexOffset;
uniform vec2 uTexRange;
varying vec2 vTexout;
void main() {
    gl_Position = vec4(aPosition.x * 2.0 - 1.0, aPosition.y * 2.0 - 1.0, 0.0, 1.0);
    vTexout = vec2(aTexCoords.x, 1.0 - aTexCoords.y);
}
"""
    lm_frag = b"""precision mediump float;
varying vec2 vTexout;
uniform sampler2D uTexUnit;
uniform float uAlphaVal;
void main() {
    vec4 c = texture2D(uTexUnit, vTexout);
    gl_FragColor = vec4(c.rgb, 1.0);
}
"""
    lm_frag_noa = b"""precision mediump float;
varying vec2 vTexout;
uniform sampler2D uTexUnit;
void main() {
    vec4 c = texture2D(uTexUnit, vTexout);
    gl_FragColor = vec4(c.rgb, 1.0);
}
"""
    lm_frag_ck = b"""precision mediump float;
varying vec2 vTexout;
uniform sampler2D uTexUnit;
uniform float uAlphaVal;
uniform vec3 uChromaKey;
void main() {
    vec4 c = texture2D(uTexUnit, vTexout);
    gl_FragColor = vec4(c.rgb, 1.0);
}
"""
    cw.add('usr/local/lib/layermanager/renderer/renderer_vert.glslv', stat.S_IFREG | 0o644, data=lm_vert, overwrite=True)
    cw.add('usr/local/lib/layermanager/renderer/renderer_frag.glslf', stat.S_IFREG | 0o644, data=lm_frag, overwrite=True)
    cw.add('usr/local/lib/layermanager/renderer/renderer_frag_no_ualpha.glslf', stat.S_IFREG | 0o644, data=lm_frag_noa, overwrite=True)
    cw.add('usr/local/lib/layermanager/renderer/renderer_frag_add_uchromakey.glslf', stat.S_IFREG | 0o644, data=lm_frag_ck, overwrite=True)

    # Patch libTegra2Renderer.so (8 bytes at 0x07dd8: mov r0,#0; bx lr) so it skips Tegra2 binary
    # shaders and compiles our standard GLSL ES 2.0 sources on Mesa 8.0.4!
    orig_so = r'd:\Projects\AI_Idrive\entrynav1\work\evfs_fs\1608752697\ev_fs\usr\lib\layermanager\renderer\libTegra2Renderer.so'
    so_data = bytearray(open(orig_so, 'rb').read())
    assert bytes(so_data[0x07dd8:0x07de0]) == bytes.fromhex('30482de90cb08de2'), 'Unexpected prologue at 0x07dd8!'
    so_data[0x07dd8:0x07de0] = bytes.fromhex('0000a0e31eff2fe1')
    cw.add('usr/lib/layermanager/renderer/libTegra2Renderer.so', stat.S_IFREG | 0o755, data=bytes(so_data), overwrite=True)
    print('  PATCH libTegra2Renderer.so (0x07dd8 -> mov r0,#0; bx lr)')

    # Patch libLayerManagerGraphicGLESv2.so: swap X11EglImage vtable relocs -> X11CopyGLES
    # (software XGetImage -> glTexImage2D, no Tegra/DRI2 EGLImage needed!) and read m_dpy from [this+0x14].
    import struct as _st
    lm_so_path = r'd:\Projects\AI_Idrive\entrynav1\work\evfs_fs\1608752697\ev_fs\usr\lib\libLayerManagerGraphicGLESv2.so'
    lm_data = bytearray(open(lm_so_path, 'rb').read())
    for rel_off, old_sym, new_sym in (
        (0x068d0, 327, 206),  # bindSurfaceTexture -> X11CopyGLES::bindSurfaceTexture
        (0x068d8, 195, 31),   # unbindSurfaceTexture -> X11Copy::unbindSurfaceTexture
        (0x068e0, 9,   120),  # createClientBuffer -> X11CopyGLES::createClientBuffer
        (0x068e8, 143, 12),   # destroyClientBuffer -> X11CopyGLES::destroyClientBuffer
        (0x068f0, 91,  46),   # createPlatformSurface -> X11Copy::createPlatformSurface
    ):
        _, r_info = _st.unpack_from('<II', lm_data, rel_off)
        assert (r_info >> 8) == old_sym, f'Unexpected sym {r_info>>8} at 0x{rel_off:x}'
        _st.pack_into('<I', lm_data, rel_off + 4, (new_sym << 8) | (r_info & 0xff))
    # Change X11CopyGLES::bindSurfaceTexture loads of m_dpy from [r7, #0x4] to [r7, #0x14]
    for ins_off in (0x18e58, 0x18f04):
        w = _st.unpack_from('<I', lm_data, ins_off)[0]
        assert (w & 0x0fff0fff) == 0x05970004, f'Unexpected insn 0x{w:08x} at 0x{ins_off:x}'
        _st.pack_into('<I', lm_data, ins_off, (w & ~0xfff) | 0x14)
    cw.add('usr/lib/libLayerManagerGraphicGLESv2.so', stat.S_IFREG | 0o755, data=bytes(lm_data), overwrite=True)
    print('  PATCH libLayerManagerGraphicGLESv2.so (X11EglImage -> X11CopyGLES software XGetImage!)')

    init_sh = """#!/bin/sh
export PATH=/bin:/sbin:/usr/bin:/usr/sbin
mount -t proc proc /proc
mount -t sysfs sysfs /sys
mount -t devtmpfs devtmpfs /dev
mount -t tmpfs tmpfs /tmp
mount -t tmpfs tmpfs /run
mkdir -p /var/log /var/run /var/tmp /dev/shm /dev/pts /mnt/data /run/dbus /tmp/.X11-unix
chmod 1777 /tmp /tmp/.X11-unix
mount -t tmpfs tmpfs /dev/shm
mount -t devpts devpts /dev/pts
echo "127.0.0.1 localhost" > /etc/hosts
ifconfig lo 127.0.0.1 up 2>&1 || ip link set lo up 2>&1 || true
mkdir -p /var/log/dlt-trace /etc/dlt
exec </dev/ttyAMA0 >/dev/ttyAMA0 2>&1
echo ""
echo "=========================================================="
echo "ENTRYNAV1 + MESA 8.0.4 (armhf) + XVFB BOOT TEST"
echo "=========================================================="
MESA_LP=/usr/lib/mesa_override:/usr/lib/arm-linux-gnueabihf/mesa-egl:/usr/lib/arm-linux-gnueabihf
LP=$MESA_LP:/opt/system/lib:/opt/media/lib:/opt/hmi/lib:/optmmc/hmi/lib:/optmmc/hbshare/lib:/usr/lib:/lib
echo "--- 1. Start dlt-daemon + dbus-daemon ---"
/usr/bin/dlt-daemon > /tmp/dltd.log 2>&1 &
sleep 1
/usr/bin/dlt-receive -o /tmp/raw.dlt 127.0.0.1 > /dev/null 2>&1 &
DLTR_PID=$!
/bin/dbus-daemon --system --fork --nopidfile 2>&1 || true
echo "--- 2. Start vmostd (dummyplugin via /etc/vmostd.conf) ---"
rm -f /run/vmost_sockstream /tmp/vmost_sockstream
/usr/bin/vmostd > /tmp/vmostd_out.log 2>&1 &
VMOST_PID=$!
sleep 2
echo "vmostd pid=$VMOST_PID alive=$(kill -0 $VMOST_PID 2>/dev/null && echo YES || echo NO)"
cat /tmp/vmostd_out.log /tmp/vmostd.log 2>/dev/null | head -n 20
ls -la /run/vmost_sockstream /tmp/vmost_sockstream 2>&1 || true
echo "--- 3. Start Xvfb :0 (800x480x24) ---"
chmod 755 /usr/bin/Xvfb
/usr/bin/Xvfb :0 -screen 0 800x480x24 -ac -nolisten tcp -fbdir /tmp > /tmp/xvfb.log 2>&1 &
XVFB_PID=$!
sleep 2
echo "Xvfb pid=$XVFB_PID alive=$(kill -0 $XVFB_PID 2>/dev/null && echo YES || echo NO)"
echo "--- 4. Start LayerManagerService (800x480, console loglevel=4) ---"
DISPLAY=:0.0 \
LD_LIBRARY_PATH=$LP \
LIBGL_DRIVERS_PATH=/usr/lib/arm-linux-gnueabihf/dri \
EGL_DRIVERS_PATH=/usr/lib/arm-linux-gnueabihf/egl \
EGL_PLATFORM=x11 EGL_DRIVER=egl_gallium EGL_SOFTWARE=1 LIBGL_ALWAYS_SOFTWARE=1 EGL_LOG_LEVEL=debug \
  /usr/bin/LayerManagerService -w800 -h480 -c4 -f0 > /tmp/lm.log 2>&1 &
LM_PID=$!
sleep 3
echo "LM pid=$LM_PID alive=$(kill -0 $LM_PID 2>/dev/null && echo YES || echo NO)"
echo "--- lm.log (startup + shader lines) ---"
cat /tmp/lm.log | head -n 50
echo "--- 5. Launch HmiMain3D (25s) ---"
mkdir -p /var/opt/hmi/data/rw /var/opt/hmi/data/ro
DISPLAY=:0.0 \
LD_LIBRARY_PATH=$LP \
LIBGL_DRIVERS_PATH=/usr/lib/arm-linux-gnueabihf/dri \
EGL_DRIVERS_PATH=/usr/lib/arm-linux-gnueabihf/egl \
EGL_PLATFORM=x11 \
EGL_DRIVER=egl_gallium \
EGL_SOFTWARE=1 \
LIBGL_ALWAYS_SOFTWARE=1 \
EGL_LOG_LEVEL=debug \
  /optmmc/hmi/bin/HmiMain3D > /tmp/hmi.log 2>&1 &
HMI_PID=$!
echo "Waiting 95s for HmiMain3D to render BMW MainMenu..."
for i in 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 19; do
  sleep 5
  ALIVE=$(kill -0 $HMI_PID 2>/dev/null && echo YES || echo NO)
  echo "  t=$((i*5))s hmi_alive=$ALIVE"
done
echo "--- Calling LayerManager D-Bus ScreenShot & ScreenShotOfSurface ---"
dbus-send --system --print-reply --dest=org.genivi.layermanagementservice /org/genivi/layermanagementservice org.genivi.layermanagementservice.ScreenShot string:"/tmp/screen.bmp" uint32:0 2>&1 || true
dbus-send --system --print-reply --dest=org.genivi.layermanagementservice /org/genivi/layermanagementservice org.genivi.layermanagementservice.ScreenShotOfSurface string:"/tmp/surf0.bmp" uint32:0 uint32:0 2>&1 || true
sleep 4
kill -TERM $DLTR_PID 2>/dev/null || true
sleep 1
echo "--- Files in /tmp/*.bmp ---"
ls -lh /tmp/*.bmp 2>&1 || true
for f in /tmp/screen.bmp /tmp/surf0.bmp; do
  if [ -f "$f" ]; then
    NZ=$(tr -d '\\0' < "$f" | wc -c)
    echo "BMP $f nonzero_bytes=$NZ"
  fi
done
echo "--- lm.log (shader/error lines) ---"
grep -iE "shader|error|fail|compile|link|screenshot|bmp|bind|eglimage|pixmap|1282" /tmp/lm.log | head -n 40
echo "--- raw.dlt (shader/error/screenshot lines) ---"
strings /tmp/raw.dlt | grep -iE "shader|compile|link|GL Error|screenshot|bmp|surf|pixmap|eglimage|first frame|rendered" | tail -n 50
echo "--- DUMP BEST BMP ---"
if [ -f /tmp/surf0.bmp ] && [ $(wc -c < /tmp/surf0.bmp) -gt 100 ]; then
  gzip -c /tmp/surf0.bmp > /tmp/surf0.bmp.gz
  echo "BEGIN_SURF0_B64"
  base64 /tmp/surf0.bmp.gz
  echo "END_SURF0_B64"
fi
if [ -f /tmp/screen.bmp ] && [ $(wc -c < /tmp/screen.bmp) -gt 100 ]; then
  gzip -c /tmp/screen.bmp > /tmp/screen.bmp.gz
  echo "BEGIN_SCREEN_B64"
  base64 /tmp/screen.bmp.gz
  echo "END_SCREEN_B64"
fi
kill $HMI_PID $LM_PID $XVFB_PID $VMOST_PID 2>/dev/null || true
echo "--- EN1_MESA_TEST_DONE ---"
reboot -f
"""
    cw.add('init', stat.S_IFREG | 0o755, data=init_sh.encode('utf-8'), overwrite=True)
    cw.close()
    print(f'Wrote {out_gz} ({os.path.getsize(out_gz):,} bytes, {cw.count} entries)')
