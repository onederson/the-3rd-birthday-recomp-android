# the-3rd-birthday-recomp-android

Native Android (`arm64-v8a`) build of *The 3rd Birthday* through static recompilation, with a Vulkan renderer tuned for phones.

> ## Download and play
> **[⬇ Download the APK (latest release)](https://github.com/onederson/the-3rd-birthday-recomp-android/releases/latest)**
>
> **[How to install (English)](TUTORIAL_EN.md)** · **[Como instalar (Português)](TUTORIAL.md)**
>
> No computer needed: install the APK, tap **Choose ISO**, pick your own copy of the game, and the phone builds the game once (about 10 minutes on a Moto G200). Then just play.

## Legal Notice

This repository and the APK **do not contain or distribute any Square Enix code, assets, or game data**. You must provide your own legal copy (UMD/ISO) of *The 3rd Birthday* (`ULUS10567`). The game code is generated and compiled **on your phone** from your own disc image. Fan translations (such as PT-BR, which only modifies `3rd.pkg`) work with your patched ISO.

## Features (Android)

- **Builds the game on the phone from your own ISO**: no PC needed. The app decrypts the program from your disc image, translates it to C (a Java port of the recompiler) and compiles it with a bundled [Zig](https://ziglang.org) compiler, up to 8 parts at a time within the free memory. The build keeps going with the app minimized, resumes if Android closes the app, and shows the time left.
- **Graphics & Frame Rate**: Live internal resolution scaling from `1x` to `4x`; target frame rates of `30`, `60`, `90`, `120`, and `144` FPS (with intermediate frames).
- **Android Vulkan Optimizations**:
  - State-specialized shaders
  - On-disk pipeline cache (`pipelines.bin`)
  - Single-pass glow resolved once per frame
  - Dedicated flip thread for presentation
  - Scissor-bounded render area
- **Audio**: SDL3 audio backend using AAudio.
- **Controls**: On-screen touch controls (swipe the right side to turn the camera, double tap to reset it, 8-way d-pad) with an interactive layout editor, plus physical controller support with button remapping.
- **Native Settings Menu**: Press the Android **Back** button (or the back gesture) to open the overlay menu with **Graphics**, **Camera**, **Controls**, **Cheats**, and **System** tabs.
- **UI & Input**: Adjustable text size and native system keyboard integration when the game requests text input.

## Performance

Tested on a **Moto G200** (Snapdragon 888 / Adreno 660, 144 Hz display) with GPU clocked at 840 MHz:

| Resolution | Target FPS | Result |
| :--- | :--- | :--- |
| 3x | 144 FPS | Hits target (144 FPS) |
| 4x | 120 FPS | Hits target (120 FPS) |
| 4x | 144 FPS | Near target (733–744 of 750 frames) |

Building the game on the phone (first launch): about 10 minutes on the G200.

## Requirements

- Android 10 or newer (`minSdk = 29`), `arm64-v8a`, Vulkan-capable GPU
- About 4.5 GB free while the game is being built (about 1.5 GB afterwards)
- 6 GB of RAM or more recommended (with less, the build takes longer)

## Building the APK yourself (developers)

See [docs/BUILD_PC_EN.md](docs/BUILD_PC_EN.md) ([Português](docs/BUILD_PC.md)). In short, on Windows:

```powershell
.\scripts\android_build.ps1 -Publish            # the APK of the Releases page: no game code, no ISO needed
.\scripts\android_build.ps1 [-Iso <path.iso>]   # a personal APK with the game built from your ISO (do not share it)
```

Add `-Install` to install it with `adb`.

## Usage

- **Settings Menu**: Press the Android **Back** button in-game to open the native settings menu.
- **User Data**: The app keeps its copy of your ISO and your saves (`memstick/`) in `Android/data/org.t3brecomp.port/files/`. Uninstalling the app deletes them.
- **Debug Options (`env.cfg`)**:
  - `SR_CTRL`: Enables the `@t3bctrl` line-protocol control channel for test drivers.
  - `SR_GPUTIME=1`: Prints per-pass GPU timestamps around command buffers.

## Status & Known Issues

- **HUD Edges**: Disabled by default on Android (see `docs/android/hud_edges_research.md`).
- **Audio at 4x/144**: the game thread sometimes waits on the GPU long enough to leave a short audio block (measured on the G200: 0-6 per 5 s at `4x/144`, none at `3x/144` or below). Rare clicks are possible at `4x/144`.

## Credits & License

- Android port: [onederson](https://github.com/onederson)
- Built on the static recompiler by BasedYuki. License: **GPL-2.0-or-later** (see `runtime/LICENSE`).
- Bundles the [Zig](https://ziglang.org) compiler (MIT license) to build the game on the phone.

## Português (resumo)

Port para Android (`arm64-v8a`) da recompilação estática de *The 3rd Birthday* (`ULUS10567`), sob licença **GPL-2.0-or-later**. **Não precisa de computador:** baixe o APK na [página de versões](https://github.com/onederson/the-3rd-birthday-recomp-android/releases/latest), instale, toque em **Escolher ISO** e escolha a sua cópia do jogo; o próprio celular monta o jogo uma vez (uns 10 minutos no Moto G200) e depois é só jogar. Nenhum arquivo ou código da Square Enix está incluído, e traduções de fãs (como a PT-BR) funcionam normalmente. Traz resolução interna de 1x a 4x ao vivo, até 144 FPS, controles por toque com editor de layout, controle físico e menu de ajustes pelo botão Voltar. **Passo a passo: [TUTORIAL.md](TUTORIAL.md).**
