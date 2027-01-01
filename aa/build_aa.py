"""Cross-compile native HU_ENTRYNAV Android Auto client (en1_aa) using Zig:
  mbedTLS 3.6.3 + nanopb + micro_aap (pure C, zero Qt/Boost/OpenSSL!)
  Exact verified Tegra 2 ABI: arm-linux-gnueabihf.2.15 -mcpu=cortex_a9-neon-d32
Zig is taken from the ZIG environment variable, tools/zig/ in this repository, or the PATH.
"""
import concurrent.futures
import glob
import os
import shutil
import subprocess
import sys

AA_DIR = os.path.dirname(os.path.abspath(__file__))
_ZIG_LOCAL = os.path.join(os.path.dirname(AA_DIR), 'tools', 'zig', 'zig.exe' if os.name == 'nt' else 'zig')
ZIG = os.environ.get('ZIG') or (_ZIG_LOCAL if os.path.isfile(_ZIG_LOCAL) else shutil.which('zig') or _ZIG_LOCAL)
MICRO = os.path.join(AA_DIR, 'ref_limcet', 'custom_ui', 'micro_aap')
MBED = os.path.join(AA_DIR, 'mbedtls')
NANOPB = os.path.join(AA_DIR, 'nanopb')
OBJ_DIR = os.path.join(AA_DIR, 'obj')
OUT = os.path.join(AA_DIR, 'en1_aa')

TARGET = ['-target', 'arm-linux-gnueabihf.2.15', '-mcpu=cortex_a9-neon-d32']  # Zig does not follow -mfpu, NEON has to go here
COMMON_CFLAGS = [
    '-std=gnu11', '-Os', '-ffunction-sections', '-fdata-sections', '-flto=thin',
    '-Wno-unused-parameter', '-Wno-sign-compare',
    f'-I{AA_DIR}',
    '-DMBEDTLS_USER_CONFIG_FILE="en1_mbedtls_config.h"',
    f'-I{os.path.join(MICRO, "include")}',
    f'-I{os.path.join(MICRO, "proto_gen")}',
    f'-I{NANOPB}',
    f'-I{os.path.join(MBED, "include")}',
    f'-I{os.path.join(MBED, "library")}',
]

OH264 = os.path.join(AA_DIR, 'openh264')
OH264_INC = [
    f'-I{os.path.join(OH264, "codec", "api", "wels")}',
    f'-I{os.path.join(OH264, "codec", "common", "inc")}',
    f'-I{os.path.join(OH264, "codec", "decoder", "core", "inc")}',
    f'-I{os.path.join(OH264, "codec", "decoder", "plus", "inc")}',
]

def compile_one(args):
    src, obj = args
    newest = max([os.path.getmtime(src), os.path.getmtime(__file__)] + [os.path.getmtime(h) for h in glob.glob(os.path.join(AA_DIR, '*.h'))])
    if os.path.isfile(obj) and os.path.getmtime(obj) >= newest:
        return (src, 0, '')
    os.makedirs(os.path.dirname(obj), exist_ok=True)
    if src.endswith('.cpp'):
        cmd = [ZIG, 'c++'] + TARGET + ['-O2', '-ffunction-sections', '-fdata-sections', '-flto=thin', '-fno-exceptions', '-fno-rtti', '-Wno-unused-parameter', '-Wno-sign-compare'] + OH264_INC + ['-c', src, '-o', obj]
    else:
        cmd = [ZIG, 'cc'] + TARGET + COMMON_CFLAGS + ['-c', src, '-o', obj]
    r = subprocess.run(cmd, capture_output=True, text=True)
    return (src, r.returncode, r.stderr)

def check_target():
    """Tegra 2 has no NEON. QEMU has, so a wrong flag shows only on the real unit."""
    src, out = os.path.join(OBJ_DIR, 'check.c'), os.path.join(OBJ_DIR, 'check.s')
    os.makedirs(OBJ_DIR, exist_ok=True)
    with open(src, 'w') as f:
        f.write('void add(int *a, const int *b, int n) { for (int i = 0; i < n; i++) a[i] += b[i]; }\n')
    r = subprocess.run([ZIG, 'cc'] + TARGET + ['-O2', '-S', src, '-o', out], capture_output=True, text=True)
    if r.returncode != 0:
        sys.exit('Zig does not work:\n' + r.stderr)
    with open(out) as f:
        fpu = [line.split()[1] for line in f if line.split()[:1] == ['.fpu']]
    if not fpu or not all(x.startswith('vfpv3-d16') for x in fpu):
        sys.exit(f'Zig builds for {fpu} instead of vfpv3-d16. The result would crash on Tegra 2.')

def main():
    if not os.path.isfile(ZIG):
        sys.exit(f'Zig not found ({ZIG}). Set ZIG or put it into tools/zig/.')
    for need in (os.path.join(MBED, 'library'), NANOPB, os.path.join(MICRO, 'src'), OH264):
        if not os.path.isdir(need):
            sys.exit(f'Missing third-party sources: {need} (see README, "Building From Source")')
    check_target()
    base_jobs = []
    # 1. mbedTLS 3.6.3 library sources
    for src in sorted(glob.glob(os.path.join(MBED, 'library', '*.c'))):
        name = os.path.basename(src)
        obj = os.path.join(OBJ_DIR, 'mbedtls', name + '.o')
        base_jobs.append((src, obj))

    # 2. nanopb core
    for name in ('pb_common.c', 'pb_encode.c', 'pb_decode.c'):
        src = os.path.join(NANOPB, name)
        base_jobs.append((src, os.path.join(OBJ_DIR, 'nanopb', name + '.o')))

    # 3. micro_aap generated protos
    proto_root = os.path.join(MICRO, 'proto_gen')
    for src in sorted(glob.glob(os.path.join(proto_root, '**', '*.pb.c'), recursive=True)):
        rel = os.path.relpath(src, proto_root)
        base_jobs.append((src, os.path.join(OBJ_DIR, 'proto', rel + '.o')))

    # 4. micro_aap core + our EntryNav1 mbedTLS/video/main adapters + zero-libc++ shims
    for src in (
        os.path.join(MICRO, 'src', 'aap_wire.c'),
        os.path.join(MICRO, 'src', 'aap_session.c'),
        os.path.join(AA_DIR, 'aap_cryptor_mbedtls.c'),
        os.path.join(AA_DIR, 'aap_audio_en1.c'),
        os.path.join(AA_DIR, 'aap_mic_en1.c'),
        os.path.join(AA_DIR, 'aap_stubs.c'),
        os.path.join(AA_DIR, 'aap_video_gl.c'),
        os.path.join(AA_DIR, 'en1_usb_aoa.c'),
        os.path.join(AA_DIR, 'en1_aa_ctl.c'),
        os.path.join(AA_DIR, 'en1_aa_input.c'),
        os.path.join(AA_DIR, 'en1_aa_state.c'),
        os.path.join(AA_DIR, 'en1_crash.c'),
        os.path.join(AA_DIR, 'en1_aa_main.c'),
        os.path.join(AA_DIR, 'cxx_shims.c'),
    ):
        name = os.path.basename(src)
        base_jobs.append((src, os.path.join(OBJ_DIR, 'core', name + '.o')))

    # 5a. OpenH264 v2.5.0 pure C++ decoder (no NEON — exact Tegra 2 VFPv3-D16!)
    sw_jobs = []
    for pat in (
        os.path.join(OH264, 'codec', 'common', 'src', '*.cpp'),
        os.path.join(OH264, 'codec', 'decoder', 'core', 'src', '*.cpp'),
        os.path.join(OH264, 'codec', 'decoder', 'plus', 'src', '*.cpp'),
    ):
        for src in sorted(glob.glob(pat)):
            rel = os.path.relpath(src, OH264)
            sw_jobs.append((src, os.path.join(OBJ_DIR, 'oh264', rel + '.o')))
    sw_jobs.append((os.path.join(AA_DIR, 'en1_h264_dec.cpp'), os.path.join(OBJ_DIR, 'core', 'en1_h264_dec.cpp.o')))

    # 5b. Hardware-decode / no-OpenH264 variant (uses en1_h264_nvomx.c if present, else stub)
    nvomx_src = os.path.join(AA_DIR, 'en1_h264_nvomx.c')
    hw_dec_src = nvomx_src if os.path.isfile(nvomx_src) else os.path.join(AA_DIR, 'en1_h264_stub.c')
    hw_jobs = [(hw_dec_src, os.path.join(OBJ_DIR, 'core', os.path.basename(hw_dec_src) + '.o'))]

    all_jobs = base_jobs + sw_jobs + hw_jobs
    print(f'Compiling {len(all_jobs)} files for HU_ENTRYNAV (SW + HW variants, Cortex-A9 VFPv3-D16 glibc 2.15)...', flush=True)
    failed = []
    with concurrent.futures.ThreadPoolExecutor(max_workers=8) as ex:
        for src, rc, err in ex.map(compile_one, all_jobs):
            if rc != 0:
                failed.append((src, err))
    if failed:
        print(f'{len(failed)} compile errors:', flush=True)
        for src, err in failed[:8]:
            print(f'--- {src} ---\n{err[:800]}', flush=True)
        sys.exit(1)

    def link_variant(out_path, rsp_name, objs):
        rsp = os.path.join(OBJ_DIR, rsp_name)
        with open(rsp, 'w', encoding='utf-8') as f:
            for o in objs:
                f.write('"' + o.replace('\\', '/') + '"\n')
        link_cmd = [ZIG, 'cc'] + TARGET + ['-s', '-flto=thin', '-Wl,--gc-sections', '-o', out_path, '@' + rsp, '-lpthread', '-ldl', '-lrt', '-lm']
        r = subprocess.run(link_cmd, capture_output=True, text=True)
        if r.returncode != 0:
            print(f'LINK FAILED ({out_path}):\n' + r.stderr, flush=True)
            sys.exit(1)
        print(f'SUCCESS: {out_path} ({os.path.getsize(out_path):,} bytes)', flush=True)

    base_objs = [obj for _, obj in base_jobs]
    link_variant(OUT, 'objs_sw.rsp', base_objs + [obj for _, obj in sw_jobs])
    out_hw = os.path.join(AA_DIR, 'en1_aa_hw')
    link_variant(out_hw, 'objs_hw.rsp', base_objs + [obj for _, obj in hw_jobs])

if __name__ == '__main__':
    main()
