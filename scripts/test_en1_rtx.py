"""Test-boot EntryNav1 RTX: measure boot, FPS, pixel brightness, and dump diagnostics."""
import os
import sys
import time

sys.path.insert(0, r'd:\Projects\AI_Idrive\IDEmu')
from idemu import en1

env_dir = r'd:\Projects\AI_Idrive\entrynav1\qemu\test_run_rtx'
os.makedirs(env_dir, exist_ok=True)
rt = en1.En1Runtime(env_dir, {'id': 'en1-test', 'name': 'en1-test', 'kind': 'en1'})
rt.start()
first_seq_t = None

try:
    for i in range(110):
        time.sleep(1)
        seq = rt.frame_seq()
        if seq > 0 and first_seq_t is None:
            first_seq_t = time.time()
            print(f'[{i:02d}s] FIRST FRAME seq={seq}!', flush=True)
        if seq > 0 and i % 4 == 0:
            fr = rt.frame_bytes()
            if fr:
                fseq, w, h, rgb = fr
                nz = sum(1 for x in rgb[::37] if x > 8)
                mx = max(rgb[::37]) if rgb else 0
                print(f'[{i:02d}s] seq={fseq} {w}x{h} max={mx} bright_samples={nz}', flush=True)
                if mx > 10 or (time.time() - first_seq_t) > 35:
                    if mx > 10:
                        time.sleep(3)
                    png, pseq = rt.screen_png()
                    out = r'd:\Projects\AI_Idrive\entrynav1\qemu\screen_rtx_test.png'
                    open(out, 'wb').write(png)
                    print(f'Saved {out} ({len(png)} bytes, seq={pseq}, max={mx}, bright={nz})', flush=True)
                    # Measure FPS over 4s
                    s1, t1 = rt.frame_seq(), time.time()
                    time.sleep(4)
                    s2, t2 = rt.frame_seq(), time.time()
                    print(f'Steady FPS: {(s2-s1)/(t2-t1):.2f} ({s2-s1} frames in {t2-t1:.2f}s)', flush=True)
                    break
        elif i % 10 == 0:
            st = rt.status()
            print(f'[{i:02d}s] state={st.get("state")} seq={seq} err={st.get("error")}', flush=True)
finally:
    rt.stop()

for fn in ('renderer.log', 'console.log'):
    p = os.path.join(rt.logd, fn)
    if os.path.exists(p):
        print(f'=== {fn} ===')
        print(open(p, 'rb').read().decode('utf-8', 'replace')[-4000:])
