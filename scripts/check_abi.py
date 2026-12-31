import os, struct, tarfile

def arm_attrs(data, label):
    e_shoff = struct.unpack_from('<I', data, 32)[0]
    e_shentsize, e_shnum, e_shstrndx = struct.unpack_from('<HHH', data, 46)
    shstrs_off = struct.unpack_from('<I', data, e_shoff + e_shstrndx*e_shentsize + 16)[0]
    cstr = lambda o: data[o:data.index(b'\x00', o)].decode('ascii','replace')
    for i in range(e_shnum):
        sh_name, sh_type, sh_flags, sh_addr, sh_off, sh_sz = struct.unpack_from('<IIIIII', data, e_shoff + i*e_shentsize)
        if cstr(shstrs_off + sh_name) == '.ARM.attributes':
            sec = data[sh_off:sh_off+sh_sz]
            p = 1
            slen = struct.unpack_from('<I', sec, p)[0]; p += 4
            z = sec.index(b'\x00', p); vendor = sec[p:z].decode(); p = z + 1
            tag = sec[p]; sz = struct.unpack_from('<I', sec, p+1)[0]; p += 5
            end = p + sz - 5
            attrs = {}
            while p < end:
                t = sec[p]; p += 1
                if t in (4, 5, 32, 67):
                    z = sec.index(b'\x00', p); v = sec[p:z].decode('ascii','replace'); p = z+1
                else:
                    v = 0; shift = 0
                    while True:
                        b = sec[p]; p += 1
                        v |= (b & 0x7f) << shift
                        if not (b & 0x80): break
                        shift += 7
                attrs[t] = v
            vfp_args = attrs.get(28, 0)
            abi = 'HARD-FP (armhf)' if vfp_args == 1 else 'SOFT-FP (armel)'
            print(f'{label:16s} cpu={attrs.get(5)!r:12s} vfp_args={vfp_args} ({abi}) vfp_arch={attrs.get(10)} cpu_arch={attrs.get(6)}')
            return
    print(f'{label:16s} NO .ARM.attributes')

tf = tarfile.open(r'd:\Projects\AI_Idrive\entrynav1\work\entrynav.tar', 'r:')
arm_attrs(tf.extractfile('hmi/bin/HmiMain3D').read(), 'HmiMain3D')
ev = r'd:\Projects\AI_Idrive\entrynav1\work\evfs_fs\1608752697\ev_fs'
for fn in (r'usr\lib\libEGL.so', r'usr\lib\libGLESv2.so', r'usr\lib\libwal2d.so', r'lib\libc-2.15.so', r'usr\lib\libX11.so.6', r'usr\bin\Xorg'):
    arm_attrs(open(os.path.join(ev, fn), 'rb').read(), os.path.basename(fn))
