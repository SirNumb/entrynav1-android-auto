import glob, os, re, xml.etree.ElementTree as ET

base = r'd:\Projects\AI_Idrive\entrynav1\raw\psdzdata\swe\swfl'
xmls = sorted(glob.glob(os.path.join(base, '*.xml.130_026_001')))
print(f'Found {len(xmls)} SWFL XML files:\n')

for xp in xmls:
    name = os.path.basename(xp).replace('.xml.130_026_001', '')
    bp = xp.replace('.xml.', '.bin.')
    sz = os.path.getsize(bp) if os.path.exists(bp) else 0
    raw_xml = open(xp, 'r', encoding='utf-8', errors='replace').read()
    # Grab DESC text cleanly
    dm = re.search(r'<DESC>(.*?)</DESC>', raw_xml, re.S)
    desc = ''
    if dm:
        desc = re.sub(r'<[^>]+>', ' ', dm.group(1))
        desc = re.sub(r'\s+', ' ', desc).strip()
    segs = re.findall(r'<SHORT-NAME>([^<]+)</SHORT-NAME>\s*<SOURCE-START-ADDRESS>([^<]+)</SOURCE-START-ADDRESS>\s*<SOURCE-END-ADDRESS>([^<]+)</SOURCE-END-ADDRESS>\s*<TARGET-START-ADDRESS>([^<]+)</TARGET-START-ADDRESS>\s*<TARGET-END-ADDRESS>([^<]+)</TARGET-END-ADDRESS>\s*<COMPRESSION-METHOD>([^<]+)</COMPRESSION-METHOD>', raw_xml)
    head = open(bp, 'rb').read(64) if os.path.exists(bp) else b''
    # quick magic guess
    magic = head[:16].hex(' ')
    asc = ''.join(chr(b) if 32<=b<127 else '.' for b in head[:32])
    print(f'=== {name} ({sz/1e6:7.2f} MB) ===')
    if desc:
        print(f'  DESC: {desc[:220]}')
    print(f'  HEAD: {magic}  |{asc}|')
    print(f'  SEGS ({len(segs)}): ' + ', '.join(f'{s[0]}[src={s[1]}-{s[2]},comp={s[5]}]' for s in segs[:4]))
