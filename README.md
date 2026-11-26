# the-3rd-birthday-recomp-android

Android port of the 3rd Birthday static recompilation.

> **Credits & Upstream**
> This repository is based on (and keeps the full history of) [BasedYuki/the-3rd-birthday-recomp](https://github.com/BasedYuki/the-3rd-birthday-recomp). All static recompilation, runtime, and renderer foundations come from the original project; this repository adds the Android (`arm64-v8a`) port. Licensed under **GPL-2.0-or-later** (inherited from upstream).

## Legal Notice

This repository **does not contain or distribute any Square Enix code, assets, or game data**. You must provide your own legal copy (UMD/ISO) of *The 3rd Birthday* (`ULUS10567`). The recompiled C code and APK assets are generated locally from your own disc image. Fan translations (such as PT-BR, which only modifies `3rd.pkg`) work with your patched ISO.

## Features (Android)

- **Graphics & Frame Rate**: Live internal resolution scaling from `1x` to `4x`; target frame rates of `30`, `60`, `90`, `120`, and `144` FPS (with intermediate frames).
- **Android Vulkan Optimizations**:
  - State-specialized shaders
  - On-disk pipeline cache (`pipelines.bin`)
  - Single-pass glow resolved once per frame
  - Dedicated flip thread for presentation
  - Scissor-bounded render area
- **Audio**: SDL3 audio backend using AAudio.
- **Controls**: On-screen touch controls with an interactive layout editor, plus physical controller support with button remapping.
- **Native Settings Menu**: Press the Android **Back** button to open the overlay menu with **Graphics**, **Camera**, **Controls**, **Cheats**, and **System** tabs.
- **UI & Input**: Adjustable text size and native system keyboard integration when the game requests text input.

## Performance

Tested on a **Moto G200** (Snapdragon 888 / Adreno 660, 144 Hz display) with GPU clocked at 840 MHz:

| Resolution | Target FPS | Result |
| :--- | :--- | :--- |
| 3x | 144 FPS | Hits target (144 FPS) |
| 4x | 120 FPS | Hits target (120 FPS) |
| 4x | 144 FPS | Near target (733–744 of 750 frames) |

## Requirements

- **Device**:
  - Android 10 or newer (`minSdk = 29`)
  - `arm64-v8a` CPU
  - Vulkan-capable GPU
- **Building on Windows**:
  - MSYS2 (UCRT64, for `eboot_decrypt` / recompiler)
  - Android SDK + NDK 30 (`30.0.16248370`)
  - JDK 17
  - Python

## Building

1. Place your own `ULUS10567` disc image (`*.iso`) in the repository root or `../game_original/`, or pass its path explicitly.
2. Build the recompiler / generate `build/ULUS10567` via `scripts/build.sh` (or let `scripts/android_build.ps1` run the EBOOT decryption and code generation steps automatically).
3. Build the Android APK (and optionally install it and push your ISO):

```powershell
.\scripts\android_build.ps1 [-Iso <path.iso>] [-Install] [-PushIso] [-Device <adb serial>] [-Debug]
```

- `-Install`: Installs the built APK via `adb install`.
- `-PushIso`: Copies your disc image to `/sdcard/Android/data/org.t3brecomp.port/files/` on the device.

## Usage

- **Settings Menu**: Press the Android **Back** button in-game to open the native settings menu.
- **User Data**: Your ISO is stored in `/sdcard/Android/data/org.t3brecomp.port/files/`.
- **Debug Options (`env.cfg`)**:
  - `SR_CTRL`: Enables the `@t3bctrl` line-protocol control channel for test drivers.
  - `SR_GPUTIME=1`: Prints per-pass GPU timestamps around command buffers.

## Status & Known Issues

- **HUD Edges**: Disabled by default on Android (see `docs/android/hud_edges_research.md`).
- **Audio Crackling at High FPS**: At `3x/144` and `4x/144`, audio can crackle because audio production falls behind real-time (measured: `91–95%` of real-time at `3x/144` and `66–75%` at `4x/144`, compared to `100%` at `1x/60`). This is under investigation.
- **Opening Save Warning**: The native settings menu does not open during the initial save warning screen.

## Credits & License

- Original static recompilation, runtime, and Vulkan renderer: [BasedYuki/the-3rd-birthday-recomp](https://github.com/BasedYuki/the-3rd-birthday-recomp)
- Android port: [onederson](https://github.com/onederson)
- License: **GPL-2.0-or-later** (see `runtime/LICENSE`)

## Português (resumo)

Este repositório é um port para Android (`arm64-v8a`) da recompilação estática de *The 3rd Birthday* (`ULUS10567`), baseado em [BasedYuki/the-3rd-birthday-recomp](https://github.com/BasedYuki/the-3rd-birthday-recomp) sob licença **GPL-2.0-or-later**. Nenhum arquivo ou código da Square Enix está incluído: você precisa da sua própria cópia (UMD/ISO), e traduções feitas por fãs (como PT-BR, que altera apenas o `3rd.pkg`) funcionam normalmente. O port traz resolução interna de 1x a 4x ao vivo, até 144 FPS, otimizações Vulkan para Android, áudio via SDL3/AAudio, controles por toque com editor de layout, suporte a controle físico e menu de ajustes nativo pelo botão Voltar. Para compilar no Windows, use `scripts/build.sh` e `scripts/android_build.ps1 -Install -PushIso`.
