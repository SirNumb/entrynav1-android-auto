import struct

p = r'd:\Projects\AI_Idrive\entrynav1\work\evfs_fs\1608752697\ev_fs\usr\lib\layermanager\renderer\libTegra2Renderer.so'
b = open(p, 'rb').read()

# Find ALL refs in .text to 0xed48 and 0xed7c
print('=== Strings in 0xed20..0xef60 ===')
pos = 0xed20
while pos < 0xef60:
    z = b.index(b'\x00', pos)
    if z > pos:
        print(f'  0x{pos:04x}: {b[pos:z].decode("ascii", "replace")!r}')
    pos = z + 1

fn_start, fn_end = 0x08bbc, 0x08bbc + 1160
print(f'\n=== Disasm helper: _ZN17ShaderProgramGLES13createProgramERKSsS1_ @ 0x{fn_start:05x} ===')
print('first 32 bytes:', b[fn_start:fn_start+32].hex(' '))

# Search literal pool at end of function or nearby for offsets resolving to 0xed48 / 0xed7c
for off in range(fn_start, fn_end, 4):
    w = struct.unpack_from('<I', b, off)[0]
    # Check LDR Rd, [PC, #imm] followed by ADD Rd, PC, Rd (classic ARM PIC)
    if (w & 0x0fff0000) == 0x059f0000:
        rd = (w >> 12) & 0xf
        imm = w & 0xfff
        if not (w & 0x00800000): imm = -imm
        lit_addr = off + 8 + imm
        if 0 <= lit_addr <= len(b) - 4:
            lit_val = struct.unpack_from('<I', b, lit_addr)[0]
            # Look forward up to 8 insns for ADD Rd, PC, Rd
            for j in range(1, 10):
                w2 = struct.unpack_from('<I', b, off + 4*j)[0]
                if (w2 & 0x0ff0000f) == (0x008f0000 | rd) or (w2 & 0x0fff0000) == 0x008f0000 and ((w2 & 0xf) == rd):
                    target = (off + 4*j + 8 + lit_val) & 0xffffffff
                    if 0xec00 <= target <= 0xf100:
                        z = b.index(b'\x00', target)
                        print(f'  0x{off:05x} -> ADD@0x{off+4*j:05x} -> STR@0x{target:05x}: {b[target:z].decode("ascii","replace")[:60]!r}')
                    break

# Also check if there's a Thumb-2 or ARM BL to glShaderBinary vs glShaderSource via .plt
print('\n=== Check .plt / .rel.plt for glShaderBinary & glShaderSource ===')
e_shoff = struct.unpack_from('<I', b, 32)[0]
e_shentsize, e_shnum, e_shstrndx = struct.unpack_from('<HHH', b, 46)
shstrs_off = struct.unpack_from('<I', b, e_shoff + e_shstrndx*e_shentsize + 16)[0]
cstr = lambda o: b[o:b.index(b'\x00', o)].decode('ascii','replace')
dynsyms = []
for i in range(e_shnum):
    sh = struct.unpack_from('<IIIIIIIIII', b, e_shoff + i*e_shentsize)
    if cstr(shstrs_off + sh[0]) == '.dynsym':
        so = struct.unpack_from('<I', b, e_shoff + sh[6]*e_shentsize + 16)[0]
        for o in range(sh[4], sh[4]+sh[5], sh[9]):
            dynsyms.append(cstr(so + struct.unpack_from('<I', b, o)[0]))
for i in range(e_shnum):
    sh = struct.unpack_from('<IIIIIIIIII', b, e_shoff + i*e_shentsize)
    if cstr(shstrs_off + sh[0]) == '.rel.plt':
        for idx, o in enumerate(range(sh[4], sh[4]+sh[5], sh[9])):
            r_off, r_info = struct.unpack_from('<II', b, o)
            sym = dynsyms[r_info >> 8]
            if 'Shader' in sym or 'Program' in sym or 'open' in sym or 'stat' in sym:
                print(f'  plt[{idx:2d}] got=0x{r_off:05x}  {sym}')
print('\n=== Check .text references to _ZN17ShaderProgramGLES13createProgramERKSsS1_ ===')
# Also check exact ARM words in createProgram around 0x08bbc..0x09044 (just first 120 words to see the exact branch!)
for off in range(0x08bbc, 0x08bbc + 120, 4):
    w = struct.unpack_from('<I', b, off)[0]
    print(f'  0x{off:05x}: {w:08x}')
