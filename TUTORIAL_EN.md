# How to install The 3rd Birthday on your Android phone (step by step, for first-timers)

> Versão em português: [TUTORIAL.md](TUTORIAL.md)

This guide takes you from zero to the game running on your phone. **No computer needed**: you download the app, pick your game file, and the phone does the rest.

---

## How this works (in 30 seconds)

The app **does not include the game**. It brings a "kitchen": when you pick your game file, the phone translates the PSP program for the phone and builds the game **once** (about 10 minutes). After that, just open it and play.

Think of a cake recipe: the app is the recipe and the oven; the ingredients (the game) have to be yours. So **do not share** the game file (`.iso`) with anyone: it belongs to Square Enix.

---

## 1. What you need

| Item | Details |
| :--- | :--- |
| Phone | Android 10 or newer, "64-bit", with Vulkan (almost every phone from 2019 on). Recommended: 6 GB of RAM or more |
| Free space | About **4.5 GB** free while the game is being built. Once done, the game takes about 1.5 GB |
| The game | Your copy of *The 3rd Birthday* as an **`.iso`** file, US version (code **ULUS10567**) |
| Charger | Recommended: keep the phone charging while the game is being built |

**Which phones can handle it?** A good mid-range phone runs it well at 1x or 2x resolution. A flagship (Snapdragon 888 or better) reaches 3x/4x at up to 144 frames per second.

---

## 2. Get the game file (`.iso`)

The `.iso` file is a "digital copy" of the PSP disc (UMD).

1. You need the **original UMD** of the game and a **modded PSP** (with "custom firmware").
2. On the PSP, use the option to copy the UMD to the memory card (search for "how to dump a UMD on PSP").
3. Move the `.iso` file to your phone (cable, memory card, however you like). The phone's **Download** folder is a good place.

Check it's the right version: the code **ULUS10567** is on the game case.

**Want the game in another language (e.g. Portuguese)?** Apply the fan translation patch to your `.iso` before picking the file in the app (it works normally here).

---

## 3. Download and install the app

1. On the phone, open: **https://github.com/onederson/the-3rd-birthday-recomp-android/releases/latest**
2. Under **Assets**, tap **`the-3rd-birthday-android-v1.1.apk`** to download it.
3. Tap the downloaded file (in the download notification or in the **Download** folder).
4. Android will warn that the app comes from an unknown source: tap **Settings**, turn on **Allow from this source** and go back.
5. Tap **Install**.

---

## 4. Build the game (first time only, about 10 minutes)

1. Open the **The 3rd Birthday** app.
2. If it asks to send notifications, tap **Allow** (that's where it shows the progress when you leave the app).
3. Tap **Choose ISO** and pick your `.iso` file (if it doesn't show up, tap the magnifier and search for the file name).
4. That's it: the phone starts building the game. The screen shows the step, the percentage and **how much time is left**.
5. When **"Ready! The game is built."** appears, tap **Play**.

While the game is being built:

- **You can leave the app and use your phone.** The build keeps going; the notification shows the progress and, at the end, says "Game ready! Tap to play".
- **It only stops if you tap Cancel** (on the screen or in the notification).
- If Android closes the app midway, just open it again: it **resumes where it stopped**.
- The phone works at full power and gets warm: that's normal. It's faster while charging.
- On a Moto G200 it took about 10 minutes. Simpler phones may take longer.

Once it's built, you can delete the `.iso` from the Download folder: the app kept a copy.

---

## 5. Play

From then on, the app opens straight into the game.

- **On-screen controls**: stick on the left to move, buttons on the right, d-pad at the top left (in the original game the d-pad moves the camera; diagonals work).
- **Turn the camera**: swipe anywhere empty on the **right side** of the screen.
- **Camera behind Aya**: double-tap on the right side of the screen.
- **Physical controller** (Bluetooth or USB): works right away. The on-screen buttons hide themselves when you use the controller.
- **Settings menu**: the phone's **Back** button, the back gesture or the ☰ button at the top of the screen. The game pauses while the menu is open.

### What's in the menu

| Tab | What it's for |
| :--- | :--- |
| **Graphics** | Internal resolution (1x to 4x: higher = prettier and heavier), frames per second (30 to 144), fill the screen, effects |
| **Camera** | Camera style, speed, invert axes |
| **Controls** | **Edit layout** of the on-screen buttons (drag, resize), map a physical controller |
| **Cheats** | Infinite ammo and more |
| **System** | **Text size** (Small, Medium, Large) and other options |

### Recommended settings to start

1. Start with **2x resolution** and **60 frames per second**.
2. If it's smooth, go up little by little (3x, 90/120/144). If it stutters or the sound breaks up, go down.
3. The game lowers the quality by itself for a while if the phone can't keep up, and goes back up when it can.

---

## 6. Saves and updates

- The game saves automatically at certain points, like on the PSP. Saves are in **Android > data > org.t3brecomp.port > files > memstick**.
- **To update the app**: download the new APK from the same page and install it **over** the old one. Your saves and the game stay. If the update changes something in the game, the app shows **"Update the game"**: tap it and wait (it uses the copy of the ISO it already has; no need to pick it again).

> **Warning:** if you **uninstall** the app, Android deletes its whole folder, **saves and the game copy included**. Before uninstalling, copy the `memstick` folder somewhere else (over the cable, on a computer it shows up under Internal storage > Android > data > org.t3brecomp.port > files).

---

## 7. Common problems

| What you see | What to do |
| :--- | :--- |
| "This ISO is not The 3rd Birthday (ULUS10567) or is damaged" | The file is another version (e.g. European or Japanese) or it's corrupted. Use the US version; if it is, dump the UMD again. |
| Low storage warning | Free up space (about 4.5 GB) and tap **Choose ISO** again. |
| The build stopped | Open the app: it shows **Resume** and continues where it stopped. |
| The build failed | Tap **Retry**. If it repeats, restart the phone and try once more. |
| The app closes right after opening | Your phone may not support Vulkan or may not be 64-bit. |
| Slow game or crackling sound | Lower the resolution and/or frames per second in the **Graphics** menu. A hot or charging phone runs slower. |

Still stuck? Open a help request in the **Issues** tab of the project page on GitHub, with your phone model and what appeared on the screen.

---

Want to build the app on a computer? See [docs/BUILD_PC_EN.md](docs/BUILD_PC_EN.md).
