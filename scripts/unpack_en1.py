import lzma, os, struct, tarfile

raw_swfl = r'd:\Projects\AI_Idrive\entrynav1\raw\psdzdata\swe\swfl'
work = r'd:\Projects\AI_Idrive\entrynav1\work'
os.makedirs(work, exist_ok=True)

# 1. Application Kernel (ANDROID! boot.img)
ak_path = os.path.join(raw_swfl, 'swfl_0000246d.bin.130_026_001')
ak = open(ak_path, 'rb').read()
magic, k_sz, k_addr, r_sz, r_addr, s_sz, s_addr, tags_addr, page_sz = struct.unpack_from('<8sIIIIIIII', ak, 0)
cmdline = ak[64:576].split(b'\x00', 1)[0].decode('ascii', 'replace')
print('=== swfl_0000246d (Application Kernel) ===')
print(f'  magic={magic} k_sz={k_sz:,} @ 0x{k_addr:08x} rd_sz={r_sz:,} page_sz={page_sz}')
print(f'  cmdline: {cmdline}')

# 2. Decompress EVFS (2465) and AFS (2466) UBI images
for sid, label, hdr_len in [
    ('00002465', 'evfs', 8),
    ('00002466', 'afs', 9),
]:
    src = os.path.join(raw_swfl, f'swfl_{sid}.bin.130_026_001')
    dst = os.path.join(work, f'{label}.ubi')
    data = open(src, 'rb').read()
    # read segment end from header? stop at logical descriptor (last 0x18c bytes)
    sz_str = data[:hdr_len].decode('ascii', 'replace')
    print(f'\n=== swfl_{sid} ({label.upper()}) expected_sz={sz_str} ===')
    if not os.path.exists(dst):
        dec = lzma.LZMADecompressor(format=lzma.FORMAT_ALONE)
        out = dec.decompress(data[hdr_len:])
        open(dst, 'wb').write(out)
        print(f'  decompressed -> {dst} ({len(out):,} bytes), magic={out[:4]!r}')
    else:
        out_sz = os.path.getsize(dst)
        print(f'  already exists -> {dst} ({out_sz:,} bytes)')

# 3. Inspect tar.lzma contents of EntryMedia (225d), EntryNav (225e), HMI data (225f)
for sid, label in [
    ('0000225d', 'entrymedia'),
    ('0000225e', 'entrynav'),
    ('0000225f', 'hmi_data'),
]:
    src = os.path.join(raw_swfl, f'swfl_{sid}.bin.130_026_001')
    tar_dst = os.path.join(work, f'{label}.tar')
    print(f'\n=== swfl_{sid} ({label}) ===')
    if not os.path.exists(tar_dst):
        data = open(src, 'rb').read()
        dec = lzma.LZMADecompressor(format=lzma.FORMAT_ALONE)
        out = dec.decompress(data)
        open(tar_dst, 'wb').write(out)
        print(f'  decompressed -> {len(out):,} bytes')
    with tarfile.open(tar_dst, 'r:') as tf:
        names = tf.getnames()
        top = sorted(set('/'.join(n.lstrip('./').split('/')[:3]) for n in names if n.lstrip('./')))
        print(f'  entries={len(names)} | top paths ({len(top)}):')
        for t in top[:35]:
            print('   ', t)
