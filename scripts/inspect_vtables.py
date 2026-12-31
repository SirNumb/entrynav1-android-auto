import struct

p = r'd:\Projects\AI_Idrive\entrynav1\work\evfs_fs\1608752697\ev_fs\usr\lib\libLayerManagerGraphicGLESv2.so'
b = open(p, 'rb').read()
e_shoff = struct.unpack_from('<I', b, 32)[0]
e_shentsize, e_shnum, e_shstrndx = struct.unpack_from('<HHH', b, 46)
shstrs_off = struct.unpack_from('<I', b, e_shoff + e_shstrndx*e_shentsize + 16)[0]
cstr = lambda o: b[o:b.index(b'\x00', o)].decode('ascii','replace')

syms = {}
for i in range(e_shnum):
    sh = struct.unpack_from('<IIIIIIIIII', b, e_shoff + i*e_shentsize)
    if cstr(shstrs_off + sh[0]) == '.dynsym':
        so = struct.unpack_from('<I', b, e_shoff + sh[6]*e_shentsize + 16)[0]
        for o in range(sh[4], sh[4]+sh[5], sh[9]):
            st_name, st_val = struct.unpack_from('<II', b, o)
            if st_val: syms[st_val] = cstr(so + st_name)

dynsyms = []
for i in range(e_shnum):
    sh = struct.unpack_from('<IIIIIIIIII', b, e_shoff + i*e_shentsize)
    if cstr(shstrs_off + sh[0]) == '.dynsym':
        so = struct.unpack_from('<I', b, e_shoff + sh[6]*e_shentsize + 16)[0]
        for o in range(sh[4], sh[4]+sh[5], sh[9]):
            dynsyms.append(cstr(so + struct.unpack_from('<I', b, o)[0]))

print('=== .rel.dyn entries in X11EglImage (0x29348..0x2936c) and X11CopyGLES (0x292f8..0x2931c) ===')
for i in range(e_shnum):
    sh = struct.unpack_from('<IIIIIIIIII', b, e_shoff + i*e_shentsize)
    if cstr(shstrs_off + sh[0]) == '.rel.dyn':
        for o in range(sh[4], sh[4]+sh[5], sh[9]):
            r_off, r_info = struct.unpack_from('<II', b, o)
            if 0x292f8 <= r_off < 0x2936c:
                print(f'  rel@0x{r_off:05x} (file 0x{o:05x}) type={r_info&0xff} sym_idx={r_info>>8} sym={dynsyms[r_info>>8]}')

print('\n=== Check X11EglImageC1 @ 0x19a18 (first 24 words) ===')
for off in range(0x19a18, 0x19a18+96, 4):
    w = struct.unpack_from('<I', b, off)[0]
    print(f'  0x{off:05x}: {w:08x}')

print('\n=== Check X11CopyGLES::bindSurfaceTexture @ 0x18e0c (first 16 words) ===')
for off in range(0x18e0c, 0x18e0c+64, 4):
    w = struct.unpack_from('<I', b, off)[0]
    print(f'  0x{off:05x}: {w:08x}')
