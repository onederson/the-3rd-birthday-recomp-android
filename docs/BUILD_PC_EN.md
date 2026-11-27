# For developers: building the APK on a PC (Windows)

> Versão em português: [BUILD_PC.md](BUILD_PC.md)

> **Players don't need this.** To play, download the ready APK and follow [TUTORIAL_EN.md](../TUTORIAL_EN.md): the phone builds the game itself.
>
> This guide is for building the app on a PC. Two ways:
> - `scripts\android_build.ps1 -Publish`: the publishable APK with **no game code** (the same as on the Releases page); no ISO needed on the PC.
> - `scripts\android_build.ps1` (without `-Publish`): a personal APK that already carries the game built from your ISO (do not share it). That is the path described below.


This guide takes you from zero to the game running on your phone. You don't need to know how to code: just follow the steps in order, calmly. The first time takes 1 to 2 hours (mostly waiting for downloads).

---

## Before you start: how this works (in 30 seconds)

The app **is not a ready-made download**. It is **built on your computer from your own copy of the game**. Think of a cake recipe: this project is the recipe, but the ingredients (the game) have to be yours. That means:

- You need a **Windows computer** to build the app (only once).
- Once built, the game runs **on the phone only**, no computer needed.
- **Do not share** the app (the `.apk` file) or the game file with anyone: they contain the game, which belongs to Square Enix.

---

## 1. What you need

| Item | Details |
| :--- | :--- |
| Computer | Windows 10 or 11, with about **20 GB free** and internet |
| Phone | Android 10 or newer. It must be "64-bit" and support Vulkan (almost every phone from 2019 on does) |
| USB cable | A cable that **transfers data** (some cheap cables only charge) |
| The game | Your copy of *The 3rd Birthday* as an **`.iso`** file, US version (code **ULUS10567**) |

**Which phones can handle it?** A good mid-range phone runs it well at 1x or 2x resolution. A flagship (Snapdragon 888 or better) reaches 3x/4x at up to 144 frames per second.

---

## 2. Get the game file (`.iso`)

The `.iso` file is a "digital copy" of the PSP disc (UMD).

1. You need the **original UMD** of the game and a **modded PSP** (with "custom firmware").
2. On the PSP, use the option to copy the UMD to the memory card (search for "how to dump a UMD on PSP").
3. Move the `.iso` file from the memory card to your computer.

Check it's the right version: the code **ULUS10567** is on the game case and in the file name of many copies.

**Want the game in another language (e.g. Portuguese)?** Apply the fan translation patch to your `.iso` first (it only changes a text file, and works normally here).

---

## 3. Install the programs on your computer (first time only)

There are 4 free programs. Install them **in order**.

### 3.1. Download this project

1. Open the project page on GitHub: https://github.com/onederson/the-3rd-birthday-recomp-android
2. Click the green **Code** button, then **Download ZIP**.
3. Right-click the downloaded ZIP and choose **Extract All...**
4. Extract it to a **short folder with no spaces**, for example `C:\t3b`.
   - Afterwards, `C:\t3b` should contain folders like `android`, `runtime` and `scripts`. If there is an extra folder in between (e.g. `C:\t3b\the-3rd-birthday-recomp-android-main\...`), move its contents up into `C:\t3b`.

### 3.2. Python

1. Download it from https://www.python.org/downloads/ (yellow "Download Python" button).
2. Open the installer and, **before clicking Install**, tick the **"Add python.exe to PATH"** box (at the bottom). This is important.
3. Click **Install Now** and wait for it to finish.

### 3.3. MSYS2

1. Download it from https://www.msys2.org (the installer link is in step 1 on that page).
2. Install it with all defaults (the folder will be `C:\msys64`).
3. At the end it opens a black window. If it doesn't, search the Start menu for **"MSYS2 UCRT64"** and open it.
4. In that window, type (or paste with a right-click) and press Enter:
   ```
   pacman -S --needed mingw-w64-ucrt-x86_64-gcc
   ```
5. When it asks something with `[Y/n]`, press **Enter**. Wait for it to finish and close the window.

### 3.4. Android Studio

1. Download it from https://developer.android.com/studio and install it with all defaults.
2. Open Android Studio once. It shows a setup wizard: click **Next** on everything, accept the licenses ("Accept") and **wait for it to download the components** (this can take a while).
3. When the "Welcome to Android Studio" screen appears, you can close it. You won't use Android Studio itself: it just installs the Android tools the project needs.

---

## 4. Put the game in the project folder

Copy your `.iso` file into `C:\t3b` (the same folder that has `android`, `runtime`, `scripts`).

---

## 5. Build the app (first time: 10 to 40 minutes)

1. Open the `C:\t3b` folder in File Explorer.
2. Click the **address bar** at the top (where the folder path is shown), delete what's there, type `powershell` and press Enter. A blue or black window opens, already in the right folder.
3. Copy and paste this command into the window and press Enter:
   ```
   powershell -ExecutionPolicy Bypass -File scripts\android_build.ps1
   ```
4. Wait. Lots of text lines will scroll by, that's normal. The first time it downloads a few more pieces by itself.
5. It worked when the last line looks like:
   ```
   APK: C:\t3b\android\app\build\outputs\apk\release\app-release.apk (162 MB)
   ```

If red text appears and it stops, see **Common problems** at the end.

---

## 6. Prepare the phone

So the computer can install the app and send the game, turn on "USB debugging" (a developer permission; you can turn it off later).

1. On the phone, open **Settings > About phone**.
2. Tap **Build number** **7 times** (on some phones it's under "Software information"). You'll see "You are now a developer".
3. Go back and open **Settings > System > Developer options** (the location varies by brand; use the Settings search and type "developer").
4. Turn on **USB debugging**.
5. Connect the phone to the computer with the cable.
6. On the phone, "Allow USB debugging?" appears. Tick **"Always allow from this computer"** and tap **Allow**.

---

## 7. Install the app and send the game to the phone

In the same window from step 5 (or open it again the same way), paste this and press Enter:

```
powershell -ExecutionPolicy Bypass -File scripts\android_build.ps1 -Install -PushIso
```

This does three things: checks the app (quick, it's already built), **installs** it on the phone and **copies the game** (1.4 GB) to the right place. Wait for `Success` and for the copy to reach 100%.

Done! You can unplug the cable.

### Alternative (without USB debugging)

If you'd rather not turn on USB debugging:

1. Copy the `app-release.apk` file (path shown at the end of step 5) to the phone and tap it to install. Android will ask you to **allow installing apps from this source**: allow it.
2. Open the app once and close it. It will say it can't find the game (this creates its folder).
3. Connect the phone to the computer with the cable and, on the phone, choose **File transfer** mode.
4. On the computer, open the phone in File Explorer and go to: **Internal storage > Android > data > org.t3brecomp.port > files**
5. Copy your `.iso` into that `files` folder.

---

## 8. Play

Open the **The 3rd Birthday** app on your phone. The first launch may take a few extra seconds.

- **On-screen controls**: stick on the left to move, buttons on the right, d-pad at the top left (in the original game the d-pad moves the camera).
- **Turn the camera**: swipe anywhere empty on the **right side** of the screen.
- **Camera behind Aya**: double-tap on the right side of the screen.
- **Physical controller** (Bluetooth or USB): works right away. The on-screen buttons hide themselves when you use the controller.
- **Settings menu**: the phone's **Back** button (or the back gesture, or the ☰ button at the top of the screen). The game pauses while the menu is open.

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
4. A phone that is **hot** or **charging** runs slower: that's normal for any heavy game.

---

## 9. Your saves

The game saves automatically at certain points, like on the PSP. Saves are in **Android > data > org.t3brecomp.port > files > memstick**.

> **Warning:** if you **uninstall** the app, Android deletes that whole folder, **saves and game included**. Before uninstalling, copy the `memstick` folder to your computer (over the cable, as in the alternative in step 7).

To **update** the app to a new version, repeat steps 3.1 (download the new ZIP into the same folder), 5 and 7. Updating does **not** delete your saves.

---

## 10. Common problems

| What you see | What to do |
| :--- | :--- |
| `No disc image (*.iso) found` | The `.iso` isn't in `C:\t3b`. Go back to step 4. |
| `MSYS2 not found` | Redo step 3.3 (install to the default `C:\msys64` and run the `pacman` command). |
| `python` is not recognized | Reinstall Python ticking **"Add python.exe to PATH"** (step 3.2). Then close and reopen the PowerShell window. |
| `could not decrypt the game program` | The `.iso` isn't the ULUS10567 version or is corrupted. Dump the UMD again. |
| Error mentioning `JAVA_HOME`, `SDK` or `NDK` | Open Android Studio again and let the wizard finish downloading everything (step 3.4). If it persists, in Android Studio go to **More Actions > SDK Manager > SDK Tools**, tick **NDK (Side by side)** and **CMake** and click OK. |
| `adb` not found or `no devices` | Check step 6: data cable, USB debugging on and "Allow" accepted on the phone. Unplug and replug the cable. |
| On the phone: "Your disc image of the game (.iso) was not found" | The game didn't reach the phone. Use step 7 (or the alternative) and check the folder `Android > data > org.t3brecomp.port > files`. |
| The app closes right after opening | Your phone may not support Vulkan or may not be 64-bit. |
| Slow game or crackling sound | Lower the resolution and/or frames per second in the **Graphics** menu. |

Still stuck? Open a help request in the **Issues** tab of the project page on GitHub, with your phone model and the error text.
