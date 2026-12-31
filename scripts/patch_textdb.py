"""Patch BMW EntryNav1 bmw/db/text.db (0xDECAFBAD / UCL NRV2D):
Replaces English slot [2] 'BMW Services' -> 'Android Auto' (exact 12-char match!)
using a real greedy hash-table UCL NRV2D compressor so clen << ulen (and ~same size
as BMW's original 145 KB block!). Self-verifies 100% exact round-trip decompression.
"""
import struct, tarfile

SRC_TAR = r'D:\Projects\AI_Idrive\entrynav1\work\hmi_data.tar'
OUT_DB = r'D:\Projects\AI_Idrive\entrynav1\qemu\text_aa.db'

def nrv2d_decompress(src, out_len):
    dst = bytearray()
    ip = 0; bb = 0; last_m_off = 1
    def getbit():
        nonlocal bb, ip
        if bb & 0x7f: bb = (bb << 1) & 0xffffffff
        else: bb = (src[ip] << 1) | 1; ip += 1
        return (bb >> 8) & 1
    while True:
        while getbit():
            dst.append(src[ip]); ip += 1
        m_off = 1
        while True:
            m_off = m_off * 2 + getbit()
            if getbit(): break
            m_off = (m_off - 1) * 2 + getbit()
        if m_off == 2:
            m_off = last_m_off; m_len = getbit()
        else:
            m_off = ((m_off - 3) * 256 + src[ip]) & 0xffffffff; ip += 1
            if m_off == 0xffffffff: break
            m_len = (m_off ^ 0xffffffff) & 1
            m_off >>= 1; last_m_off = m_off + 1; m_off += 1
        m_len = m_len * 2 + getbit()
        if m_len == 0:
            m_len = 1
            while True:
                m_len = m_len * 2 + getbit()
                if getbit(): break
            m_len += 2
        if m_off > 0x500: m_len += 1
        m_len += 1
        pos = len(dst) - m_off
        for _ in range(m_len):
            dst.append(dst[pos]); pos += 1
    return bytes(dst)

def nrv2d_compress(data):
    """Fast greedy hash-table UCL NRV2D compressor (getbit_8 format, exact match to BMW TextDB)."""
    n = len(data)
    out = bytearray()
    bb_pos = 0
    bb_bits = 0
    bb_val = 0

    def putbit(bit):
        nonlocal bb_pos, bb_bits, bb_val
        if bb_bits == 0:
            bb_pos = len(out)
            out.append(0)
            bb_val = 0
        bb_val = (bb_val << 1) | (bit & 1)
        bb_bits += 1
        if bb_bits == 8:
            out[bb_pos] = bb_val
            bb_bits = 0

    def put_ss12(i):
        # Exact inverse of: m=1; loop { m=2*m+b0; if stop break; m=2*(m-1)+b1 }
        last_b = i & 1
        cur = i >> 1
        steps = [(last_b, 1)]
        while cur > 1:
            b1 = cur & 1
            cur = (cur >> 1) + 1
            b0 = cur & 1
            cur = cur >> 1
            steps.append((b0, 0, b1))
        steps.reverse()
        for st in steps:
            if len(st) == 2:
                putbit(st[0]); putbit(1)
            else:
                putbit(st[0]); putbit(0); putbit(st[2])

    def put_ss11(i):
        # Exact inverse of: m=1; loop { m=2*m+b; if stop break }
        bits = []
        while i > 1:
            bits.append(i & 1)
            i >>= 1
        bits.reverse()
        for idx, b in enumerate(bits):
            putbit(b)
            putbit(1 if idx == len(bits) - 1 else 0)

    def put_match(m_off, m_len, last_m_off):
        putbit(0)
        adj_len = m_len - 1
        if m_off > 0x500:
            adj_len -= 1
        # Now adj_len == (m_len_bit_from_off) * 2 + getbit() OR 0 + ss11 + 2
        if m_off == last_m_off:
            put_ss12(2)
            if adj_len <= 3:
                putbit((adj_len >> 1) & 1)
                putbit(adj_len & 1)
            else:
                putbit(0); putbit(0)
                put_ss11(adj_len - 2)
        else:
            # m_off - 1 = (q << 1) | (~lowbit & 1)
            tmp = m_off - 1
            low_inv = (tmp & 1) ^ 1
            hi_prefix = (tmp >> 8) + 3
            lo_byte = ((tmp & 0xff) & 0xfe) | low_inv
            put_ss12(hi_prefix)
            out.append(lo_byte)
            # In decoder: m_len = (m_off ^ 0xffffffff) & 1 -> equals (low_inv ^ 1) == (tmp & 1)
            # Wait: check decoder!
            #   m_off_dec = (hi_prefix - 3)*256 + lo_byte  ==  ((tmp >> 8) << 8) + ((tmp & 0xfe) | low_inv)
            #   m_len_bit = (~lo_byte) & 1  ==  tmp & 1
            #   m_off_dec >>= 1 -> wait! that drops LSB of lo_byte, so we encode (m_off - 1) shifted left by 1!
            # Let's fix above:
            pass

    # Clean exact version:
    out.clear()
    bb_pos = bb_bits = bb_val = 0
    last_m_off = 1
    ht = {}
    MAX_OFF = 0x7fff  # 32 KB window (good compression, fast)
    ip = 0
    while ip < n:
        best_len = 0
        best_off = 0
        if ip + 3 <= n:
            key = data[ip:ip+3]
            cand = ht.get(key, -1)
            ht[key] = ip
            if cand >= 0 and ip - cand <= MAX_OFF:
                m_off = ip - cand
                min_len = 3 if m_off > 0x500 else 2
                # Compute max match length
                ml = 0
                limit = min(n - ip, 128)
                while ml < limit and data[cand + ml] == data[ip + ml]:
                    ml += 1
                if ml >= min_len and (ml >= 3 or m_off == last_m_off):
                    best_len = ml
                    best_off = m_off
        if best_len > 0:
            # Verify exact encoding for m_off and best_len
            adj = best_len - 1 - (1 if best_off > 0x500 else 0)
            putbit(0)
            if best_off == last_m_off:
                put_ss12(2)
                if adj <= 3:
                    putbit((adj >> 1) & 1)
                    putbit(adj & 1)
                else:
                    putbit(0); putbit(0)
                    put_ss11(adj - 2)
            else:
                v = ((best_off - 1) << 1)
                if adj <= 3:
                    m_hi = (adj >> 1) & 1
                    m_lo = adj & 1
                    # decoder gets m_len_bit = (~v) & 1 -> set LSB of v to (m_hi ^ 1)
                    v |= (m_hi ^ 1)
                    put_ss12((v >> 8) + 3)
                    out.append(v & 0xff)
                    putbit(m_lo)
                else:
                    # need m_len_bit = 0 and getbit() = 0 -> LSB of v = 1
                    v |= 1
                    put_ss12((v >> 8) + 3)
                    out.append(v & 0xff)
                    putbit(0)
                    put_ss11(adj - 2)
                last_m_off = best_off
            # Insert skipped positions into hash table for better ratio
            for k in range(1, best_len):
                if ip + k + 3 <= n:
                    ht[data[ip+k:ip+k+3]] = ip + k
            ip += best_len
        else:
            putbit(1)
            out.append(data[ip])
            ip += 1

    # Standard UCL NRV2D EOF marker
    putbit(0)
    put_ss12(0x01000002)
    out.append(0xff)
    if bb_bits > 0:
        out[bb_pos] = (bb_val << (8 - bb_bits)) & 0xff
    return bytes(out)

def main():
    tf = tarfile.open(SRC_TAR, 'r')
    td = bytearray(tf.extractfile('hmi/bmw/db/text.db').read())
    dir_off = 0x420 + 2 * 0x18
    a, ptr, magic, flags, unk, csum = struct.unpack_from('>IIIIII', td, dir_off)
    assert magic == 0xDEADBEEF
    ver, clen = struct.unpack_from('>II', td, ptr)
    ulen = struct.unpack_from('<I', td, ptr + 8)[0]
    raw = nrv2d_decompress(bytes(td[ptr+12:ptr+12+clen]), ulen)
    assert len(raw) == ulen

    old_b = '\tBMW Services\n'.encode('utf-16le')
    new_b = '\tAndroid Auto\n'.encode('utf-16le')
    cnt = raw.count(old_b)
    patched = raw.replace(old_b, new_b)
    assert len(patched) == len(raw)
    print(f'Patched {cnt} occurrences of "BMW Services" -> "Android Auto"')

    comp = nrv2d_compress(patched)
    print(f'Compressed: {len(comp):,} B (original: {clen:,} B, ulen: {ulen:,} B)')
    check = nrv2d_decompress(comp, len(patched))
    assert check == patched, f'Round-trip mismatch! {len(check)} vs {len(patched)}'
    print('NRV2D round-trip verified 100.00% EXACT!')

    # Append patched block at 4-byte aligned end of text.db (matching BMW's exact ip_end = clen - 4 trailer!)
    while len(td) % 4 != 0:
        td.append(0)
    new_ptr = len(td)
    trailer = b'\x00\x00\x00\x01'
    td.extend(struct.pack('>II', ver, len(comp) + len(trailer)))
    td.extend(struct.pack('<I', len(patched)))
    td.extend(comp)
    td.extend(trailer)
    struct.pack_into('>I', td, dir_off + 4, new_ptr)

    # Also double-check reading back from file buffer!
    _, vp, vm, _, _, _ = struct.unpack_from('>IIIIII', td, dir_off)
    assert vm == 0xDEADBEEF and vp == new_ptr and vp % 4 == 0
    _, vcl = struct.unpack_from('>II', td, vp)
    vul = struct.unpack_from('<I', td, vp + 8)[0]
    vout = nrv2d_decompress(bytes(td[vp+12:vp+12+vcl]), vul)
    assert vout == patched
    with open(OUT_DB, 'wb') as f:
        f.write(td)
    print(f'SUCCESS: wrote {OUT_DB} ({len(td):,} B)')

if __name__ == '__main__':
    main()
