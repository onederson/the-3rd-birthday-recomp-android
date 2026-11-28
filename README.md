# the-3rd-birthday-recomp-android

**English** | [Português](README.pt-BR.md)

[![Release](https://img.shields.io/github/v/release/onederson/the-3rd-birthday-recomp-android?label=Release&color=2EA043)](https://github.com/onederson/the-3rd-birthday-recomp-android/releases/latest)
[![Platform](https://img.shields.io/badge/Platform-Android%2010%2B%20(arm64--v8a)-3DDC84?logo=android&logoColor=white)](#requirements)
[![Graphics](https://img.shields.io/badge/Graphics-Vulkan-AC162C?logo=vulkan&logoColor=white)](#vulkan-renderer--mobile-gpu-optimizations)
[![License](https://img.shields.io/badge/License-GPL--2.0--or--later-blue)](runtime/LICENSE)

A native Android (`arm64-v8a`) port of *The 3rd Birthday* (`ULUS10567`) through **static recompilation**, with a custom Vulkan renderer tuned for mobile GPUs.

**This is not PSP emulation:** the game's MIPS executable (`EBOOT.BIN`) is decrypted, statically translated into C, and compiled into native ARM64 code (`libgame.so`) **directly on your phone** — no PC required.

Built on the upstream static recompiler by **[BasedYuki](https://github.com/BasedYuki/the-3rd-birthday-recomp)**.

> [!NOTE]
> **No game files, assets, or Square Enix code are included.** You must provide your own legal copy (`.iso` of `ULUS10567`). Fan translations (such as PT-BR, which only modifies `3rd.pkg`) work out of the box with your patched ISO.

> [!IMPORTANT]
> **No computer needed:** install the APK, tap **Choose ISO**, and select your `.iso` file. Your phone builds the game once (about 10 minutes on a Moto G200), keeps building even if minimized, and keeps the built game when you update the app.

---

## Download & Install

**[⬇ Download the latest APK](https://github.com/onederson/the-3rd-birthday-recomp-android/releases/latest)**

Step-by-step guides: **[How to install (English)](TUTORIAL_EN.md)** · **[Como instalar (Português)](TUTORIAL.md)**

1. Download and install the APK on your phone (Android 10+, `arm64-v8a`, Vulkan).
2. Open **The 3rd Birthday**, tap **Choose ISO**, and pick your `ULUS10567` `.iso` file.
3. Wait for the one-time on-device build to finish (~10 minutes on a Snapdragon 888), then tap **Play**.

---

## What Was Built (Android Port)

This repository brings *The 3rd Birthday* to Android as a self-contained native app, covering the entire pipeline from ISO decryption to mobile GPU optimization:

### On-Device Recompiler & Builder (No PC Required)
- **ISO Import & Decryption**: Reads your `.iso` and decrypts `EBOOT.BIN` directly on the phone via JNI.
- **Java Port of the Static Recompiler**: Full port of `prxload`, `imports`, `entry`, `analyze`, `codegen`, and `split` to run natively on Android.
- **Bundled Zig Compiler**: Compiles the generated C code into `libgame.so` (`-O2`, without per-instruction debug trace hooks) using up to 8 parallel jobs scaled to available free RAM.
- **Background-Safe & Update-Proof**: The build continues when the app is minimized, shows estimated time remaining, resumes if Android stops the process, and preserves your compiled `libgame.so` across app updates.

### Vulkan Renderer & Mobile GPU Optimizations
- **Live Resolution Scaling (`1x` – `4x`)**: Change internal rendering resolution on the fly without restarting the game.
- **High Refresh Rate (`30` / `60` / `90` / `120` / `144` FPS)**: Generates intermediate frames with a dedicated flip thread for presentation and gradual HFR fallback if a scene gets heavy.
- **State-Specialized Fragment Shaders & Pipelines**: Builds pipelines for exact draw flags and texture functions, stripping unused depal/low-res shader paths.
- **On-Disk Pipeline Cache (`pipelines.bin`)**: Saves compiled Vulkan pipelines across sessions to eliminate repeat shader stutters.
- **Mobile Bandwidth & Pass Optimizations**:
  - Single-pass glow buffer resolved once per frame (one palette read per `1x` block).
  - Scissor-bounded render area matching the drawn region.
  - No-load/no-store depth passes for replays and opaque full-screen sprite passes.
  - Partial feedback snapshots copying only the used region of the target.
  - Automatic Vulkan surface and swapchain recreation when returning from the background.

### Controls, Audio & Android Integration
- **Touch Controls & Layout Editor**: Swipe the right side of the screen to aim/turn the camera, double-tap for `R3`, 8-way d-pad, analog deadzone, plus an interactive layout editor (drag buttons, resize individually, or reset).
- **Physical Controllers**: Full controller support with button remapping.
- **Native Settings Overlay**: Press the Android **Back** button (or back gesture) anytime to open the overlay with **Graphics**, **Camera**, **Controls**, **Cheats**, and **System** tabs, live FPS readout, device recommendations, and adjustable text size.
- **Native System Keyboard**: Integrates Android's on-screen keyboard (`sceUtilityOsk`) with full UTF-8 support for accented names.
- **Native AAudio Output**: Audio goes straight to Android's AAudio (low latency, buffer sized to the phone's own burst), reopens itself if the output device changes (headphones, Bluetooth) and pauses in the background; SDL3 audio stays as a fallback.
- **Smooth Movies**: Cutscenes are decoded by the phone's hardware video decoder on its own thread, a few frames ahead, and converted with NEON; they stay in sync with their audio and never step back a frame.
- **Polish & Diagnostics**: Immersive fullscreen, custom adaptive + monochrome launcher icon, Windows path separator compatibility for saves (`memstick/`), and crash reports identifying the faulting PC and caller (`library + offset`).

---

## Performance

Tested on a **Moto G200** (Snapdragon 888 / Adreno 660, 144 Hz display, GPU clocked at 840 MHz):

| Resolution | Target FPS | Result |
| :--- | :--- | :--- |
| `3x` | `144 FPS` | Hits target (`144 FPS`) |
| `4x` | `120 FPS` | Hits target (`120 FPS`) |
| `4x` | `144 FPS` | Near target (`733–744` of `750` frames) |

Also tested at full speed (game at 30, picture at 60 FPS with intermediate frames, audio in real time) in v1.4:

| Phone | Chip | Settings | Result |
| :--- | :--- | :--- | :--- |
| Galaxy A71 | Snapdragon 730 / Adreno 618 | `1x`, 60 FPS (automatic) | 59–60 FPS, audio 100% |
| Galaxy S10+ | Exynos 9820 / Mali-G76 | `4x`, xBRZ `4x`, 60 FPS | 58–60 FPS, audio 98–100% |

First-launch on-device compilation takes **~10 minutes** on the Moto G200 (longer on mid-range phones).

---

## Requirements

- **OS & ABI**: Android 10 or newer (`minSdk = 29`), `arm64-v8a`, Vulkan-capable GPU.
- **Storage**: ~4.5 GB free during the one-time build (~1.5 GB afterwards).
- **RAM**: 6 GB or more recommended (devices with less RAM still work, with fewer parallel compile jobs).

---

## Usage & Data

- **Settings Menu**: Press the Android **Back** button or gesture in-game to open the settings overlay.
- **Game & Save Data**: Stored in `Android/data/org.t3brecomp.port/files/` (including your imported ISO copy and `memstick/` saves). Uninstalling the app removes these files.
- **Debug Options (`env.cfg`)**:
  - `SR_CTRL`: Enables the `@t3bctrl` line-protocol control channel for automated test drivers.
  - `SR_GPUTIME=1`: Prints per-pass GPU timestamps around command buffers.

---

## Status & Known Issues

- **HUD Edges**: Disabled by default on Android (see [docs/android/hud_edges_research.md](docs/android/hud_edges_research.md)).
- **Audio at `4x` / `144 FPS`**: At the highest resolution and refresh rate, the game thread may occasionally wait on the GPU long enough to drop a short audio block (0–6 per 5 s measured on the Moto G200; none at `3x / 144 FPS` or lower). Rare audio clicks are possible at `4x / 144 FPS`.

---

## Building from Source (Developers)

See the full PC build guides: **[docs/BUILD_PC_EN.md](docs/BUILD_PC_EN.md)** · **[docs/BUILD_PC.md](docs/BUILD_PC.md)**.

In short, on Windows (PowerShell):

```powershell
.\scripts\android_build.ps1 -Publish            # Release APK (no game code, no ISO needed)
.\scripts\android_build.ps1 [-Iso <path.iso>]   # Personal APK with game code built from your ISO (do not share)
```

Add `-Install` to deploy directly over `adb`.

---

## Credits & License

- **Android Port**: [onederson](https://github.com/onederson)
- **Upstream Static Recompiler**: [BasedYuki](https://github.com/BasedYuki/the-3rd-birthday-recomp) — licensed under **GPL-2.0-or-later** (see [runtime/LICENSE](runtime/LICENSE)).
- **Bundled Tools & Libraries**: [Zig](https://ziglang.org) (MIT, bundled for on-device compilation), [SDL3](https://libsdl.org) (zlib), [stb](https://github.com/nothings/stb) (`stb_truetype` / `stb_image`, MIT / Public Domain).

*The 3rd Birthday* and all related marks are trademarks of Square Enix. This project is not affiliated with or endorsed by Square Enix.
