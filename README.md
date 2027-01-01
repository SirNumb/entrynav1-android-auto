# EntryNav1 (`HU_ENTRYNAV`) Native Android Auto & QEMU/IDEmu Port

A lightweight, native **Android Auto** client (`en1_aa`) and **QEMU/IDEmu** bring-up toolkit targeting the **BMW EntryNav1 (`HU_ENTRYNAV`)** head unit (NVIDIA Tegra 2, dual-core ARM Cortex-A9 @ 1 GHz, **VFPv3-D16 / no NEON**, glibc 2.15, hard-float).

> **Legal / Proprietary Notice:** This repository contains **zero proprietary BMW firmware, binaries, keys, certificates, or databases**. (`aa/aap_cryptor_mbedtls.c` holds the public Google Automotive Link reference certificate and key that open Android Auto head units use.) You must supply your own legally obtained firmware/PSdZData files locally. See [`.gitignore`](.gitignore) for all excluded paths.

> **State:** developed on a PC. USB, the Tegra 2 decoder, ALSA sound, the microphone and the picture on BMW's own LayerManager are **not confirmed on a real EntryNav1 yet**. They are built for the unit, but only tested on a PC against stand-ins, see [Tested How](#tested-how).

---

## Highlights

- **Pure C native Android Auto client (`en1_aa` `667 KB` SW / `en1_aa_hw` `338 KB` Tegra 2 HW):**
  - Full encrypted **TLS 1.2** handshake (`mbedTLS 3.6.3` with minimal [`en1_mbedtls_config.h`](aa/en1_mbedtls_config.h), `TLS-ECDHE-RSA-WITH-AES-128-GCM-SHA256`, 32 KB BIO buffers) + `nanopb` + `micro_aap` — zero Qt, zero Boost, zero OpenSSL, compiled with ThinLTO (`-flto=thin`) and `--gc-sections`.
  - **Three transports (`--usb`, `--tcp`, `--dev`):** pure Linux `usbfs` **USB AOA 2.0** (`en1_usb_aoa.c`, zero `libusb` — switches an Android phone to accessory mode, leaves sticks, headsets, hubs and iPhones alone, ends cleanly on unplug and, with `--reconnect`, waits for the next phone), direct **TCP/IP** (`--tcp <ip>:5277` with `TCP_NODELAY`), and QEMU **virtio-serial** (`--dev /dev/vport0p6`).
  - **Async video pipeline:** dedicated worker thread owns `EGLContext` + decoder (`en1_h264_nvomx.c` Tegra 2 `libnvomx.so` `OMX.Nvidia.h264.decode` in `en1_aa_hw`, or OpenH264 in `en1_aa`), decoupled via a 16-slot NAL ring queue. When the decoder does not keep up, the session waits at most 0.3 s, leaves pictures out and asks the phone for a key frame, so sound and iDrive input go on.
  - **Zero-copy GLESv2 YUV420p renderer:** allocates Y/U/V textures once (`glTexImage2D`) and streams updates via `glTexSubImage2D` with fragment-shader stride cropping (`u_umax_y`/`u_umax_uv`) onto GENIVI LayerManager (`libilmClient.so`) surface `0xAA01`. The surface appears with the first new picture, so no old or black one is seen.
  - **48 kHz 16-bit stereo PCM audio with auto ALSA + software mixer & ducking:** auto-detects QEMU `/dev/vport0p7` (`en1.aud`) or real EntryNav1 ALSA via `dlopen("libasound.so.2")` (`EN1_ALSA_DEV`, else `default`, `TDM1_O_ENT`, `TDM2_O_ENT1`, `plughw:0,0` in this order); 16 kHz mono navigation/system prompts linearly upsample 3× and mix cleanly over 48 kHz media with automatic ~−12 dB music ducking.
  - **Native BMW iDrive input** via real `vmostd` `0xE5.01` MOST telegrams (`RotaryEncoder` `0xC10`, `PushButton` `0xC20`) with full knob steps and automatic `vmostctl` respawn.
  - **Zero-CPU background keep-alive:** pressing **`MENU`** hides surface `0xAA01` and sends `VIDEO_FOCUS_NATIVE` (phone stops video encoding/streaming completely while navigation & audio stay live); `SIGUSR1` restores `VIDEO_FOCUS_PROJECTED`, and the picture returns with the next key frame. `--menu home` makes `MENU` open the Android Auto home screen, and only a double press leaves to iDrive.
  - **The car comes first:** another program can take the screen with `car on` on the control socket, for a reversing camera or parking view. The surface is hidden at once, without waiting for decoder or phone, and neither the phone, `SIGUSR1` nor `show` brings it back before `car off`. `en1_aa` does not notice a camera on its own, see [Known Limitations](#known-limitations-dev-bench-vs-real-car).
  - **Control socket** (`--ctl <path>`): small text commands for other programs, see [below](#control-socket).
  - **A crash leaves a trace:** a fatal signal (`SIGSEGV`, `SIGILL`, `SIGBUS`, `SIGFPE`, `SIGABRT`) prints one line — the signal, the faulting address, the last stage and the session state — before the program ends, then the signal takes its normal course. On a first run on the unit a silent death becomes a line that says where.
- **Menu watcher (`en1_aa_menu`, `40 KB`):** connects to BMW's `dlt-daemon` (`127.0.0.1:3490`) to trigger `en1_aa` (or send `SIGUSR1` if already live) from real `HmiMain3D` activity transitions. Everything after `--` goes to `en1_aa`: `en1_aa_menu -- --usb --reconnect`.
- **Start script (`en1_aa.sh`):** starts, stops and watches `en1_aa`, with limits so that a fault never becomes a restart loop, see [below](#start-with-the-car).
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
        MENU["en1_aa_menu<br/>(40 KB)"]
        AA["en1_aa<br/>(667 KB SW / 338 KB HW,<br/>surface 0xAA01)"]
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

The sizes of the Android Auto programs are from a build with Zig 0.14.1. All other numbers were measured directly inside the running EntryNav1 rootfs and `entrynav.tar`; the RAM of `en1_aa` and `en1_aa_menu` is from an earlier build:

### Disk size
| Component | Size |
|---|---|
| `en1_aa` (SW OpenH264 + ALSA + USB AOA 2.0 + trimmed mbedTLS 3.6.3 + async GLES2 + PCM mixer, ThinLTO) | **`667 KB`** (`682,832 B`) |
| `en1_aa_hw` (Tegra 2 `libnvomx.so` HW decode + ALSA + USB AOA 2.0 + trimmed mbedTLS + async GLES2 + PCM mixer, ThinLTO) | **`338 KB`** (`345,648 B`) |
| `en1_aa_menu` (DLT menu watcher) | **`40 KB`** (`41,344 B`) |
| **Total Android Auto added** | **`0.39 MB` (HW) / `0.72 MB` (SW)** |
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
| `aa/en1_aa_main.c` | Main loop, transports (`--usb` / `--tcp` w/ `TCP_NODELAY` / `--dev`), time limits, reconnect, `VideoFocus` |
| `aa/en1_aa_state.c` | Who has the screen (driver, car), events from the other threads to the session |
| `aa/en1_aa_input.c` | iDrive Controller from `vmostctl` |
| `aa/en1_aa_ctl.c` | Control socket |
| `aa/en1_aa.sh` | Start script with a guard against restart loops |
| `aa/en1_probe.sh` | Read-only look at a head unit before the first test |
| `aa/en1_usb_aoa.c` | Pure Linux `usbfs` USB AOA 2.0 initiator & Bulk IN/OUT socketpair bridge (zero `libusb`) |
| `aa/aap_video_gl.c` | Dedicated async video decode/render worker thread, zero-copy `glTexSubImage2D` + stride-crop BT.601 YUV420p shader, GENIVI `ilm_*` surface `0xAA01` |
| `aa/aap_audio_en1.c` | Auto QEMU (`/dev/vport0p7`) or real EntryNav1 ALSA (`dlopen("libasound.so.2")`) 48 kHz stereo PCM sink with 3× mono upsampling and −12 dB music-ducking mixer |
| `aa/aap_mic_en1.c` | Microphone through ALSA, off unless `EN1_ALSA_MIC` is set |
| `aa/aap_cryptor_mbedtls.c` | `mbedTLS 3.6.3` TLS 1.2 client wrapper (32 KB BIO buffers) |
| `aa/en1_mbedtls_config.h` | Minimal `MBEDTLS_USER_CONFIG_FILE` stripping TLS 1.3, DTLS, server mode, and unused ciphers |
| `aa/en1_h264_nvomx.c` | Tegra 2 OpenMAX IL 1.1.2 hardware H.264 decoder (`dlopen("libnvomx.so")` → `OMX.Nvidia.h264.decode`, low-latency DPB disable) linked into `en1_aa_hw` |
| `aa/en1_h264_dec.cpp` | OpenH264 v2.5.0 software decoder wrapper (`en1_aa`, QEMU/IDEmu fallback) |
| `aa/en1_aa_menu.c` | `dlt-daemon` (`:3490`) activity watcher that launches `en1_aa` or sends `SIGUSR1` |
| `aa/build_aa.py` | Dual SW+HW ThinLTO cross-compiler script using Zig (`arm-linux-gnueabihf.2.15`) |
| `tests/` | Host tests, no phone, head unit or QEMU needed |
| `scripts/build_en1_rtx.py` | Assembles the local QEMU `cpio` rootfs from your own extracted firmware images |
| `scripts/patch_textdb.py` | UCL NRV2D decoder/recompressor for EntryNav1 `text.db` (research utility) |

---

## Building From Source

### Prerequisites
- **Zig** `0.14.1` (used as the ARMv7 cross-compiler targeting `glibc 2.15` / Cortex-A9 without NEON)
- **Python 3.10+** (with `ubireader` if assembling a local rootfs)
- Third-party sources placed locally in `aa/`: `mbedtls` (`3.6.3`, from the release archive), `openh264` (`v2.5.0`), `nanopb` (`0.4.9.1`, the version `micro_aap` was generated with), and `micro_aap` (`ref_limcet/custom_ui/micro_aap`)

`micro_aap` is under GPL-3.0, so that also applies to a finished `en1_aa` that is passed on.

### Compile `en1_aa`, `en1_aa_hw`, and `en1_aa_menu`
```powershell
python -X utf8 aa/build_aa.py
zig cc -target arm-linux-gnueabihf.2.15 -mcpu=cortex_a9-neon-d32 -Os -Wall -s aa/en1_aa_menu.c aa/en1_crash.c -o aa/en1_aa_menu -lrt
```
Zig is taken from the `ZIG` environment variable, `tools/zig/` in this repository, or the `PATH`.

`build_aa.py` always outputs both variants from the same object cache:
- `aa/en1_aa` — with OpenH264 software decoder (for QEMU/IDEmu)
- `aa/en1_aa_hw` — without OpenH264 (links `en1_h264_nvomx.c` if present, otherwise `en1_h264_stub.c`)

### Target ABI
```
-target arm-linux-gnueabihf.2.15 -mcpu=cortex_a9-neon-d32
```
Tegra 2 does **not** have NEON; all binaries are built strictly for VFPv3-D16 hard-float and `glibc 2.15`.

Do not use `-mfpu=vfpv3-d16`: Zig (seen with 0.14.1) ignores it and produces NEON code. That runs in QEMU, whose Cortex-A9 has NEON, and would crash with `SIGILL` on Tegra 2. `build_aa.py` stops when the compiler is set up like that. (The ELF label `Tag_Advanced_SIMD_arch` is still there, it comes from Zig's own startup files.)

---

## Running

### On a Real EntryNav1 Bench Unit / Car
Copy `en1_aa_hw` (Tegra 2 hardware H.264 decode) — or `en1_aa` (OpenH264 software fallback) — onto EntryNav1:
```sh
# Direct USB phone plug-in (AOA 2.0, no ADB needed):
./en1_aa_hw --usb

# Or over Ethernet/USB-LAN/Wi-Fi to Android Auto Headunit Server:
./en1_aa_hw --tcp <phone-or-pc-ip>:5277

# Wait for the phone, and start again after unplugging:
./en1_aa_hw --usb --reconnect --background --ctl /tmp/en1_aa.sock
```

Before the first test, `sh en1_probe.sh` lists what the unit has. It only reads.

| Option | |
|---|---|
| `--reconnect` | Wait for the phone and start again after each session, with growing pauses (2 s to 60 s) |
| `--background` | Start without taking the screen |
| `--menu hide\|home` | `MENU` leaves to iDrive at once (default), or opens the Android Auto home screen and leaves on a double press |
| `--ctl <path>` | Control socket |
| `--seconds <n>` | Stop after n seconds |
| `--daemon <pid file> <log file>` | Run in the background |

| Variable | |
|---|---|
| `EN1_ALSA_DEV` | Sound device, the only one tried when set. `/etc/asound.conf` also has `dev_test1`, wired to `TDM1_O_ENT` |
| `EN1_ALSA_MIC` | Microphone device. Without it the phone gets no microphone |
| `EN1_ILM_LAYER` | Adds the surface to this LayerManager layer. Without it the existing layers are listed in the log |
| `EN1_LABEL_LOG` | File in which `en1_label.so` logs the first iDrive labels. Off by default, as they can be private |

#### Control Socket
One command per line, one answer per line. Only the user that started `en1_aa` can open it.
```
show | hide              on the screen, or in the background
car on | car off         the car needs the screen / gives it back. Wins over everything else
night on | night off     dark or light look
audio on | audio off     the phone may play / has to be quiet
key <code> | rotary <n>  as from the controller
status                   shown=1 wanted=1 car=0 state=7
```
A closed connection does not count as `car off`. `night` and `audio` also hold for later sessions. With `audio off` the phone is told once per session; `micro_aap` still says yes when an app on the phone asks for the speakers again.

#### Start With the Car
Put `en1_aa.sh` beside `en1_aa_hw`. `sh en1_aa.sh start` and `stop` are for use by hand, `boot` is for a start with the car:
- After a crash it starts `en1_aa` again, at most 3 times.
- When three starts with the car in a row did not last 30 seconds, `boot` does nothing any more until `start` is used by hand.
- It never restarts the head unit, and its log stays below about 1 MB.

It is not hooked into the unit's own start. Options go into `en1_aa.conf` beside the script (see the top of the script).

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
  - OpenH264 software decode at 800×480 runs on one core, without NEON code. Its speed there is not measured yet.
  - EntryNav1 already ships NVIDIA's Tegra 2 hardware video decode stack in `/usr/lib/`:
    - `libnvomx.so` (`516 KB`), `libnvomxilclient.so` (`60 KB`), `libnvmm_video.so` (`1.13 MB`), `libnvmedia.so` (`49 KB`), `libnvrm.so`, `libnvos.so`, `libnvavp.so`.
  - `en1_aa_hw` uses it through `en1_h264_nvomx.c`. Not confirmed on a real unit yet. There is no automatic change to OpenH264: that is the other program, `en1_aa`.

---

## Tested How

`tests/run.sh` builds the parts for a Linux PC (or WSL) with `gcc` and runs them with the address, undefined behaviour and thread sanitizers. The other side is always a small stand-in: a fake kernel USB interface, `libasound`, `libilmClient`/EGL/GLES, `libnvomx`, `vmostctl`, `dlt-daemon`, and a script that plays the phone.
```sh
sh tests/run.sh                                # everything the sources in aa/ allow
MBEDTLS=/path/to/mbedtls sh tests/run.sh       # mbedTLS from another folder
```
With all third-party sources of the real build in `aa/` (and `ffmpeg` with `libx264`), one test runs the whole `en1_aa` with the real `micro_aap`, `mbedTLS` and `OpenH264`: login, an H.264 video, music, controller, microphone, `car on`/`car off`, goodbye, a second session and a pulled cable.

These tests show that the logic is right, not that a real unit, phone or driver behaves as assumed.

---

## Known Limitations (Dev Bench vs. Real Car)

1. **Developer Headunit Server / `virtio-serial` reconnect quirks:**
   - Because `virtio-serial` does not propagate TCP FIN/EOF when `en1_aa` closes, Google's single-session developer Headunit Server (`adb forward tcp:5277`) can occasionally enter a stale `Ignoring encrypted frame with no ssl` or `Communication error 7` state. This does **not** apply to real USB AOA or direct TCP/IP Wi-Fi sockets where disconnect resets TLS immediately.
2. **Adding new items inside BMW's compiled `HmiMain3D`:**
   - `hmi/bmw/db/` contains only `text.db`, `speech.db`, and `images-vehicle.db` (no editable XML/JSON menu tree). Menu items are compiled into `HmiMain3D` or registered dynamically via `A4A_CRemotingServer` (Etch/RHMI), which enforces BMW's `SAS` certificate check.
3. **Keys the phone may ignore:** `micro_aap` only announces the knob, left, right, press, HOME and a few media keys. `BACK`, up and down are sent, but not announced.
4. **No goodbye to the phone:** `micro_aap` has no call for it. The connection just closes, and after a phone that stopped answering the USB device is reset.
5. **The controller still reaches iDrive:** `en1_aa` only listens to the MOST messages, so iDrive's menu behind the picture moves too.
6. **The reversing camera is not detected:** `en1_aa` only leaves the screen for it when another program sends `car on`. Whether BMW's camera picture lies above surface `0xAA01` by itself is not known. Try that standing still before driving with it.
7. **`en1_devd` has no password.** Its TCP port only listens on `127.0.0.1`. `--any` opens it to the network, for a bench only.
8. **QEMU USB passthrough & SLiRP:**
   - The stock Windows `qemu-system-arm.exe` bundled with IDEmu lacks `usb-host` passthrough and `-netdev user` (`libslirp`), and the current `virt` kernel config does not enumerate `-device qemu-xhci`.

---

## License & Disclaimer

Released into the public domain under [**The Unlicense**](LICENSE) — free to use, modify, redistribute, or integrate into GPL-3.0 or any other project with no restrictions. *(Third-party dependencies fetched separately at build time — `mbedTLS`, `OpenH264`, `nanopb`, and `micro_aap` — remain under their own respective licenses.)*

Personal research and interoperability project. Not affiliated with or endorsed by BMW AG, Google LLC, or NVIDIA Corporation. Do not commit or redistribute any proprietary firmware, keys, certificates, or assets.
