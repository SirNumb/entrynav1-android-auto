import os, struct, gzip, lzma, io, re

out = r'd:\Projects\AI_Idrive\entrynav1\work\flsl'
seg3 = open(os.path.join(out, 'installer_zImage'), 'rb').read()
seg4 = open(os.path.join(out, 'installer_fs.raw'), 'rb').read()

# Parse ANDROID! boot image header
magic, k_sz, k_addr, r_sz, r_addr, s_sz, s_addr, tags_addr, page_sz, unused1, unused2 = struct.unpack_from('<8sIIIIIIIIII', seg3, 0)
name = seg3[48:64].split(b'\x00', 1)[0].decode('ascii', 'replace')
cmdline = seg3[64:576].split(b'\x00', 1)[0].decode('ascii', 'replace')
print(f'=== ANDROID! Boot Image ===')
print(f'  magic={magic} page_sz={page_sz} name={name!r}')
print(f'  kernel:  sz={k_sz:,} @ load 0x{k_addr:08x}')
print(f'  ramdisk: sz={r_sz:,} @ load 0x{r_addr:08x}')
print(f'  second:  sz={s_sz:,} @ load 0x{s_addr:08x}')
print(f'  tags:    0x{tags_addr:08x}')
print(f'  cmdline: {cmdline!r}')

def page_align(n):
    return ((n + page_sz - 1) // page_sz) * page_sz

k_off = page_sz
kernel = seg3[k_off:k_off + k_sz]
open(os.path.join(out, 'kernel_zImage'), 'wb').write(kernel)
print(f'  zImage[0:48]: {kernel[:48].hex(" ")}')

# Check if zImage has gzip payload (try all offsets of 1f 8b 08 00)
pos = 0
dec = None
while True:
    i = kernel.find(b'\x1f\x8b\x08', pos)
    if i < 0:
        break
    try:
        d = gzip.GzipFile(fileobj=io.BytesIO(kernel[i:])).read()
        if len(d) > 100000:
            print(f'  valid gzip @ 0x{i:x} -> {len(d):,} bytes')
            dec = d
            break
    except Exception:
        pass
    pos = i + 1

if dec:
    open(os.path.join(out, 'installer_vmlinux_raw'), 'wb').write(dec)
    for m in re.findall(rb'Linux version [^\x00\n]{10,200}', dec):
        print('  VERSION:', m.decode('ascii', 'replace'))
    tegra = sorted(set(x.decode('ascii', 'replace') for x in re.findall(rb'tegra[0-9]{1,3}[a-z0-9_]*', dec, re.I)))
    print('  tegra ids:', tegra[:25])
    if b'IKCFG_ST' in dec:
        s = dec.index(b'IKCFG_ST') + 8
        e = dec.index(b'IKCFG_ED', s)
        cfg = gzip.decompress(dec[s:e]).decode('utf-8', 'replace')
        open(os.path.join(out, 'installer_kernel.config'), 'w').write(cfg)
        print(f'  EXTRACTED /proc/config.gz ({len(cfg.splitlines())} lines)!')
        for line in cfg.splitlines():
            if any(k in line for k in ('CONFIG_ARCH_TEGRA', 'CONFIG_MACH_', 'CONFIG_CPU_V', 'CONFIG_TEGRA_', 'CONFIG_CMDLINE', 'CONFIG_ARM_APPENDED', 'CONFIG_DEVTMPFS', 'CONFIG_TMPFS', 'CONFIG_EXT4', 'CONFIG_SQUASHFS', 'CONFIG_UBIFS', 'CONFIG_MTD_NAND', 'CONFIG_FB_TEGRA', 'CONFIG_ANDROID')):
                if line.endswith('=y') or line.endswith('=m') or 'CONFIG_CMDLINE=' in line:
                    print('    ', line)

# Inspect ramdisk if present
if r_sz > 0:
    r_off = k_off + page_align(k_sz)
    rd = seg3[r_off:r_off + r_sz]
    print(f'  ramdisk[0:16]: {rd[:16].hex(" ")}')

# Inspect seg4
print(f'\n=== seg4 (Installer FS) len={len(seg4):,} head={seg4[:32].hex(" ")} ===')
for sig, lbl in [(b'\x5d\x00\x00', 'lzma'), (b'\xfd7zXZ\x00', 'xz'), (b'\x1f\x8b\x08', 'gzip'), (b'ustar', 'ustar'), (b'hsqs', 'squashfs'), (b'BZh', 'bzip2')]:
    idx = seg4.find(sig)
    if idx != -1:
        print(f'  found {lbl} @ 0x{idx:x}')
try:
    d4 = lzma.decompress(seg4, format=lzma.FORMAT_ALONE)
    print(f'  seg4 raw LZMA decompressed: {len(d4):,} bytes! head={d4[:64]}')
    open(os.path.join(out, 'installer_fs.tar'), 'wb').write(d4)
except Exception as e:
    print('  seg4 LZMA error:', e)
