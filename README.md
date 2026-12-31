# EntryNav1 (`HU_ENTRYNAV`) Native Android Auto & QEMU/IDEmu Port

A lightweight, native **Android Auto** client (`en1_aa`) and **QEMU/IDEmu** bring-up toolkit targeting the **BMW EntryNav1 (`HU_ENTRYNAV`)** head unit (NVIDIA Tegra 2, dual-core ARM Cortex-A9 @ 1 GHz, **VFPv3-D16 / no NEON**, glibc 2.15, hard-float).

> **Legal / Proprietary Notice:** This repository contains **zero proprietary BMW firmware, binaries, keys, certificates, or databases**. You must supply your own legally obtained firmware/PSdZData files locally. See [`.gitignore`](.gitignore) for all excluded paths.

---

## Highlights

- **Pure C native Android Auto client (`en1_aa` `661 KB` SW / `en1_aa_hw` `314 KB` Tegra 2 HW):**
  - Full encrypted **TLS 1.2** handshake (`mbedTLS 3.6.3` with minimal [`en1_mbedtls_config.h`](aa/en1_mbedtls_config.h), `TLS-ECDHE-RSA-WITH-AES-128-GCM-SHA256`, 32 KB BIO buffers) + `nanopb` + `micro_aap` — zero Qt, zero Boost, zero OpenSSL, compiled with ThinLTO (`-flto=thin`) and `--gc-sections`.
  - **Three transports (`--usb`, `--tcp`, `--dev`):** pure Linux `usbfs` **USB AOA 2.0** (`en1_usb_aoa.c`, zero `libusb` — auto-switches Android phones on plug-in and exits cleanly on unplug), direct **TCP/IP** (`--tcp <ip>:5277` with `TCP_NODELAY`), and QEMU **virtio-serial** (`--dev /dev/vport0p6`).
  - **Async video pipeline:** dedicated worker thread owns `EGLContext` + decoder (`en1_h264_nvomx.c` Tegra 2 `libnvomx.so` `OMX.Nvidia.h264.decode` in `en1_aa_hw`, or dual-core OpenH264 in `en1_aa`), decoupled via a 16-slot NAL ring queue so H.264 decode & VSync `eglSwapBuffers` never block audio or iDrive input.
  - **Zero-copy GLESv2 YUV420p renderer:** allocates Y/U/V textures once (`glTexImage2D`) and streams updates via `glTexSubImage2D` with fragment-shader stride cropping (`u_umax_y`/`u_umax_uv`, zero CPU `memcpy`) onto GENIVI LayerManager (`libilmClient.so`) surface `0xAA01`.
  - **48 kHz 16-bit stereo PCM audio with auto ALSA + software mixer & ducking:** auto-detects QEMU `/dev/vport0p7` (`en1.aud`) or real EntryNav1 ALSA via `dlopen("libasound.so.2")` (`EN1_ALSA_DEV` / `default` / `TDM1_O_ENT` / `TDM2_O_ENT1`); 16 kHz mono navigation/system prompts linearly upsample 3× and mix cleanly over 48 kHz media with automatic ~−12 dB music ducking.
  - **Native BMW iDrive input** via real `vmostd` `0xE5.01` MOST telegrams (`RotaryEncoder` `0xC10`, `PushButton` `0xC20`) with buffered reads and automatic `vmostctl` respawn for unlimited drive duration.
  - **Zero-CPU background keep-alive:** pressing **`MENU`** hides surface `0xAA01` and sends `VIDEO_FOCUS_NATIVE` (phone stops video encoding/streaming completely while navigation & audio stay live); `SIGUSR1` restores `VIDEO_FOCUS_PROJECTED` instantaneously (`0ms`, fresh IDR keyframe). Graceful `ByeByeRequest` on shutdown.
- **Menu watcher (`en1_aa_menu`, `8.8 KB`):** connects to BMW's `dlt-daemon` (`127.0.0.1:3490`) to trigger `en1_aa` (or send `SIGUSR1` if already live) from real `HmiMain3D` activity transitions.
- **RTX-accelerated QEMU bring-up (`IDEmu`):**
  - `liben1gl.so` forwards guest EGL/GLESv2 calls over `virtio-serial` (`en1.gl`, `en1.gl2`) to host `glhost7.exe` (RTX 4060 offscreen rendering into shared memory).
  - `liben1most.so` provides a soft-float `vmostd` plugin injecting real iDrive knob/button telegrams (`0xE5.01`), `NetworkMaster` (`0x02.00`), and `PowerMode` (`0xD1.02`).
  - `en1_devd` provides a hot-reload dev channel over `127.0.0.1:9001` (`PUT`, `RUN`).

---

## Architecture

```mermaid
flowchart LR
    subgraph Host["Host PC (Windows 11 / IDEmu)"]
        PHONE["Android Phone<br/>(Android Auto Headunit Server)"]
        ADB["ADB forward<br/>tcp:5277"]
        RELAY["IDEmu en1.py<br/>_aa_relay_thread"]
        GLHOST["glhost7.exe<br/>(RTX 4060 GLESv2)"]
        AUD["winmm.dll waveOut<br/>(48 kHz stereo PCM)"]
        UI["IDEmu Web UI<br/>(127.0.0.1:8765)"]
    end

    subgraph Guest["QEMU virt (EntryNav1 ARMv7 Userspace)"]
        HMI["BMW HmiMain3D<br/>(surface 0x0001)"]
        DLT["dlt-daemon<br/>(:3490)"]
        MENU["en1_aa_menu<br/>(8.8 KB)"]
        AA["en1_aa<br/>(656 KB SW / 304 KB HW,<br/>surface 0xAA01)"]
        EGL["liben1gl.so +<br/>libilmClient.so"]
        VMOST["vmostd +<br/>liben1most.so"]
    end

    PHONE <--> ADB <--> RELAY
    RELAY <-->|"virtio-serial en1.aa<br/>(/dev/vport0p6)"| AA
    AA -->|"virtio-serial en1.aud<br/>(/dev/vport0p7)"| AUD
    AA --> EGL -->|"virtio-serial en1.gl2"| GLHOST
    HMI --> EGL -->|"virtio-serial en1.gl"| GLHOST
    UI -->|"MOST 0xE5.01"| VMOST
    VMOST --> HMI
    VMOST --> AA
    HMI --> DLT --> MENU -->|"launch / SIGUSR1"| AA
```

---

## Measured Footprint

All numbers below are measured directly inside the running EntryNav1 rootfs and `entrynav.tar`:

### Disk size
| Component | Size |
|---|---|
| `en1_aa` (SW OpenH264 + ALSA + USB AOA 2.0 + trimmed mbedTLS 3.6.3 + async GLES2 + PCM mixer, ThinLTO) | **`661 KB`** (`677,116 B`) |
| `en1_aa_hw` (Tegra 2 `libnvomx.so` HW decode + ALSA + USB AOA 2.0 + trimmed mbedTLS + async GLES2 + PCM mixer, ThinLTO) | **`314 KB`** (`321,668 B`) |
| `en1_aa_menu` (DLT menu watcher) | **`8.8 KB`** (`8,816 B`) |
| **Total Android Auto added** | **`0.32 MB` (HW) / `0.65 MB` (SW)** |
| BMW `HmiMain3D` binary | `19.0 MB` (`18.1 MiB`) |
| BMW `nav/` binaries + style assets *(excluding map databases)* | **`165.9 MB`** |

### Live RAM usage (`/proc/<pid>/status`, idle / pre-video)
| Process | `VmRSS` (actual RAM) | `VmSize` (virtual) |
|---|---|---|
| `en1_aa_menu` | **`1.2 MB`** | `1.6 MB` |
| `en1_aa` *(pre-video)* | **`2.3 MB`** | `12.4 MB` |
| `HmiMain3D` | **`71.8 MB`** | `1,235 MB` |

*(Once live 800×480 H.264 decoding starts, OpenH264 + YUV plane textures add a modest working buffer on top of the `2.3 MB` baseline — still a fraction of `HmiMain3D` alone and far lighter than the multi-process stock `nav/` suite.)*

---

## Repository Layout

| Path | Description |
|---|---|
| `aa/en1_aa_main.c` | Main loop, transports (`--usb` / `--tcp` w/ `TCP_NODELAY` / `--dev`), auto-respawning `vmostd` input thread, background `VideoFocus` (`MENU` / `SIGUSR1` / `SIGUSR2`) |
| `aa/en1_usb_aoa.c` | Pure Linux `usbfs` USB AOA 2.0 initiator & Bulk IN/OUT socketpair bridge (zero `libusb`) |
| `aa/aap_video_gl.c` | Dedicated async video decode/render worker thread, zero-copy `glTexSubImage2D` + stride-crop BT.601 YUV420p shader, GENIVI `ilm_*` surface `0xAA01` |
| `aa/aap_audio_en1.c` | Auto QEMU (`/dev/vport0p7`) or real EntryNav1 ALSA (`dlopen("libasound.so.2")`) 48 kHz stereo PCM sink with 3× mono upsampling and −12 dB music-ducking mixer |
| `aa/aap_cryptor_mbedtls.c` | `mbedTLS 3.6.3` TLS 1.2 client wrapper (32 KB BIO buffers) |
| `aa/en1_mbedtls_config.h` | Minimal `MBEDTLS_USER_CONFIG_FILE` stripping TLS 1.3, DTLS, server mode, and unused ciphers |
| `aa/en1_h264_nvomx.c` | Tegra 2 OpenMAX IL 1.1.2 hardware H.264 decoder (`dlopen("libnvomx.so")` → `OMX.Nvidia.h264.decode`, low-latency DPB disable) linked into `en1_aa_hw` |
| `aa/en1_h264_dec.cpp` | Dual-core OpenH264 v2.5.0 software decoder wrapper (`en1_aa`, QEMU/IDEmu fallback) |
| `aa/en1_aa_menu.c` | `dlt-daemon` (`:3490`) activity watcher that launches `en1_aa` or sends `SIGUSR1` |
| `aa/build_aa.py` | Dual SW+HW ThinLTO cross-compiler script using Zig (`arm-linux-gnueabihf.2.15`) |
| `scripts/build_en1_rtx.py` | Assembles the local QEMU `cpio` rootfs from your own extracted firmware images |
| `scripts/patch_textdb.py` | UCL NRV2D decoder/recompressor for EntryNav1 `text.db` (research utility) |

---

## Building From Source

### Prerequisites
- **Zig** (used as the ARMv7 cross-compiler targeting `glibc 2.15` / Cortex-A9 without NEON)
- **Python 3.10+** (with `ubireader` if assembling a local rootfs)
- Third-party sources placed locally in `aa/`: `mbedtls` (`3.6.3`), `openh264` (`v2.5.0`), `nanopb`, and `micro_aap` (`ref_limcet/custom_ui/micro_aap`)

### Compile `en1_aa`, `en1_aa_hw`, and `en1_aa_menu`
```powershell
python -X utf8 aa/build_aa.py
zig cc -target arm-linux-gnueabihf.2.15 -mcpu=cortex_a9 -mfpu=vfpv3-d16 -Os -Wall -s aa/en1_aa_menu.c -o aa/en1_aa_menu
```
`build_aa.py` always outputs both variants from the same object cache:
- `aa/en1_aa` — with OpenH264 software decoder (for QEMU/IDEmu)
- `aa/en1_aa_hw` — without OpenH264 (links `en1_h264_nvomx.c` if present, otherwise `en1_h264_stub.c`)

### Target ABI
```
-target arm-linux-gnueabihf.2.15 -mcpu=cortex_a9 -mfpu=vfpv3-d16
```
Tegra 2 does **not** have NEON; all binaries are built strictly for VFPv3-D16 hard-float and `glibc 2.15`.

---

## Running

### On a Real EntryNav1 Bench Unit / Car
Copy `en1_aa_hw` (Tegra 2 hardware H.264 decode) — or `en1_aa` (OpenH264 software fallback) — onto EntryNav1:
```sh
# Direct USB phone plug-in (AOA 2.0, no ADB needed):
./en1_aa_hw --usb

# Or over Ethernet/USB-LAN/Wi-Fi to Android Auto Headunit Server:
./en1_aa_hw --tcp <phone-or-pc-ip>:5277

# Optional: override EntryNav1 ALSA PCM device (default tries: default, TDM1_O_ENT, TDM2_O_ENT1)
EN1_ALSA_DEV=TDM1_O_ENT ./en1_aa_hw --usb
```

### On Dev Bench / IDEmu (QEMU)

1. Assemble your local rootfs using your own extracted firmware (`scripts/build_en1_rtx.py`).
2. Start **IDEmu** (`http://127.0.0.1:8765/`) and boot the EntryNav1 environment.
3. On your Android phone: enable **USB debugging**, open **Android Auto → Developer settings → Start headunit server**.
4. IDEmu automatically maintains `adb forward tcp:5277 tcp:5277` and bridges `:5277` to guest `/dev/vport0p6`.
5. Launch `en1_aa` via the IDEmu toolbar button or via the configured `dlt-daemon` menu trigger.
   - Press **`MENU`** to hide Android Auto to the background (audio and navigation stay live).
   - Trigger again to resume instantaneously via `SIGUSR1`.

---

## Performance & Hardware Decode Roadmap

- **Current (IDEmu / PC):** OpenH264 software decode + RTX 4060 GLESv2 easily achieves smooth **30 fps**.
- **Real EntryNav1 (Tegra 2, no NEON):**
  - With OpenH264 software decode at 800×480, expect ~25–30 fps on light/static screens and ~15–25 fps during heavy full-screen map panning.
  - EntryNav1 already ships NVIDIA's Tegra 2 hardware video decode stack in `/usr/lib/`:
    - `libnvomx.so` (`516 KB`), `libnvomxilclient.so` (`60 KB`), `libnvmm_video.so` (`1.13 MB`), `libnvmedia.so` (`49 KB`), `libnvrm.so`, `libnvos.so`, `libnvavp.so`.
  - Planned next step: add an `en1_h264_nvomx.c` backend that `dlopen`s `libnvomx.so` when `/dev/nvhost-ctrl` exists (real car) and falls back to OpenH264 in QEMU/IDEmu.

---

## Known Limitations (Dev Bench vs. Real Car)

1. **Developer Headunit Server / `virtio-serial` reconnect quirks:**
   - Because `virtio-serial` does not propagate TCP FIN/EOF when `en1_aa` closes, Google's single-session developer Headunit Server (`adb forward tcp:5277`) can occasionally enter a stale `Ignoring encrypted frame with no ssl` or `Communication error 7` state. This does **not** apply to real USB AOA or direct TCP/IP Wi-Fi sockets where disconnect resets TLS immediately.
2. **Adding new items inside BMW's compiled `HmiMain3D`:**
   - `hmi/bmw/db/` contains only `text.db`, `speech.db`, and `images-vehicle.db` (no editable XML/JSON menu tree). Menu items are compiled into `HmiMain3D` or registered dynamically via `A4A_CRemotingServer` (Etch/RHMI), which enforces BMW's `SAS` certificate check.
3. **QEMU USB passthrough & SLiRP:**
   - The stock Windows `qemu-system-arm.exe` bundled with IDEmu lacks `usb-host` passthrough and `-netdev user` (`libslirp`), and the current `virt` kernel config does not enumerate `-device qemu-xhci`.

---

## License & Disclaimer

Released into the public domain under [**The Unlicense**](LICENSE) — free to use, modify, redistribute, or integrate into GPL-3.0 or any other project with no restrictions. *(Third-party dependencies fetched separately at build time — `mbedTLS`, `OpenH264`, `nanopb`, and `micro_aap` — remain under their own respective licenses.)*

Personal research and interoperability project. Not affiliated with or endorsed by BMW AG, Google LLC, or NVIDIA Corporation. Do not commit or redistribute any proprietary firmware, keys, certificates, or assets.
