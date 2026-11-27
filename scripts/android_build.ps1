# Builds the Android APK from your own disc image of the game, on your PC.
#   .\scripts\android_build.ps1 [-Iso <path.iso>] [-Install] [-Device <adb serial>] [-PushIso] [-Debug]
#   .\scripts\android_build.ps1 -Publish [-Install]   (publishable APK: no disc image, no game code)
#
# 1. decrypts the EBOOT from the disc image (once; needs MSYS2 like scripts/setup.ps1)
# 2. generates the C code (tools under runtime/tools, Python only) into build/<game>/gen
# 3. prepares build/<game>/apk_assets (image.bin, entry point, VFPU tables, fonts)
# 4. runs Gradle (android/) -> android/app/build/outputs/apk/...
# 5. -Install: adb install; -PushIso: copies the disc image into the app's folder on the phone
#
# The APK contains code made from YOUR disc: it is for your own use. Do not share it.
# -Publish builds the APK anyone can download instead: it has no game code or data; it carries the
# zig compiler and a compile kit, and the phone builds the game from the player's own disc.
param([string]$Iso = '', [string]$Game = 'ULUS10567', [string]$Msys = '',
      [switch]$Install, [switch]$PushIso, [string]$Device = '', [switch]$Debug, [switch]$Publish)

$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
$out = Join-Path $root "build\$Game"
$elf = Join-Path $root "dumps\${Game}_EBOOT.elf"
$base = '0x08804000'
$rtt = Join-Path $root 'runtime\tools'
New-Item -ItemType Directory -Force $out | Out-Null

# MSYS2 (only needed once, for step 1): the usual install folders, or -Msys <folder>
if (-not $Msys) {
    foreach ($c in 'C:\msys64', (Join-Path $env:USERPROFILE 'tools\msys64'), 'D:\msys64', 'E:\msys64') {
        if (Test-Path "$c\usr\bin\bash.exe") { $Msys = $c; break }
    }
}

if (-not $Publish -and -not $Iso) {
    $cand = @(Get-ChildItem $root -Filter *.iso -ErrorAction SilentlyContinue) +
            @(Get-ChildItem (Join-Path $root '..\game_original') -Filter *.iso -ErrorAction SilentlyContinue)
    if ($cand.Count -eq 0) { throw "No disc image (*.iso) found; pass -Iso <path>." }
    $Iso = $cand[0].FullName
}
if (-not $Publish) { "disc image: $Iso" }

# 1. decrypted EBOOT
if (-not $Publish -and -not (Test-Path $elf)) {
    if (-not $Msys -or -not (Test-Path "$Msys\usr\bin\bash.exe")) {
        throw 'MSYS2 not found. Install it from https://www.msys2.org (default C:\msys64) and, in its UCRT64 window, run: pacman -S --needed mingw-w64-ucrt-x86_64-gcc'
    }
    New-Item -ItemType Directory -Force (Split-Path $elf) | Out-Null
    $env:MSYSTEM = 'UCRT64'; $env:CHERE_INVOKING = '1'
    Push-Location $root
    try {
        & "$Msys\usr\bin\bash.exe" -lc ('ED=runtime/third_party/eboot_decrypt; T=$(mktemp -d); ' +
            'for c in AES SHA1 bn ec kirk_engine amctrl; do gcc -O2 -w -c $ED/libkirk/$c.c -o $T/$c.o; done; ' +
            'g++ -std=c++17 -O2 -w -I$ED/shim -I$ED $ED/eboot_decrypt.cpp $ED/PrxDecrypter.cpp $T/*.o -static -s -o $T/ed.exe && ' +
            '$T/ed.exe "$1" "$2"') _ $Iso $elf
    } finally { Pop-Location }
    if (-not (Test-Path $elf)) { throw 'could not decrypt the game program from the disc image' }
}

function Invoke-Py { python -I @args; if ($LASTEXITCODE) { throw "python $($args[0]) failed" } }

# 2. generated code (same steps and hooks as scripts/build.sh step 1)
$toml = Join-Path $root "versions\$Game.toml"
$hooks = ((python -I (Join-Path $root 'tools\toml_addrs.py') --hooks $toml) + ',' +
          (python -I (Join-Path $root 'tools\mods_gen.py') --hooks)) -split ',' | Where-Object { $_ } | Sort-Object -Unique
$hooks = $hooks -join ','
$recomp = Join-Path $out 'recomp.c'
$hooksFile = Join-Path $out 'hooks.txt'
$stale = (-not $Publish) -and (-not (Test-Path $recomp) -or ((Get-Item $elf).LastWriteTime -gt (Get-Item $recomp).LastWriteTime) -or
         ((Get-Item (Join-Path $rtt 'codegen.py')).LastWriteTime -gt (Get-Item $recomp).LastWriteTime) -or
         ((Get-Item $toml).LastWriteTime -gt (Get-Item $recomp).LastWriteTime) -or
         ($hooks -ne ((Get-Content $hooksFile -ErrorAction SilentlyContinue) -join '')))
if ($stale) {
    Invoke-Py (Join-Path $rtt 'prxload.py') $elf $base "--out=$out\image.bin"
    Invoke-Py (Join-Path $rtt 'imports.py') $elf $base "--toml=$out\imports.toml" | Out-Null
    Invoke-Py (Join-Path $rtt 'analyze.py') $elf "--base=$base" "--toml=$out\functions.toml" --quiet
    Invoke-Py (Join-Path $rtt 'codegen.py') $elf $recomp "--base=$base" "--toml=$out\functions.toml" "--hooks=$hooks" |
        Where-Object { $_ -notmatch '^DEBUG' }
    if (Test-Path "$out\gen") { Remove-Item "$out\gen" -Recurse -Force }
    Invoke-Py (Join-Path $root 'tools\split_recomp.py') $recomp "$out\gen"
    Set-Content $hooksFile $hooks -NoNewline
}
Invoke-Py (Join-Path $root 'tools\toml_addrs.py') $toml "$out\game_addrs.h"
Invoke-Py (Join-Path $root 'tools\mods_gen.py') --gen $out
if ($Publish) { Set-Content $hooksFile $hooks -NoNewline }
else { Invoke-Py (Join-Path $root 'tools\write_launch_cfg.py') $elf $base "$out\launch.cfg" }

# 3. APK assets
if ($Publish) {
    # 3p. zig (aarch64 Linux build; static) as lib/arm64-v8a/libzig.so: Android only lets an app run
    # executables that come as native libraries of its APK. Its lib/ is cut to what `zig cc` needs to
    # compile C for aarch64-linux-musl without linking a libc (24 MB instead of 217 MB).
    $zv = '0.17.1'
    $zdeps = Join-Path $root 'android\deps'
    New-Item -ItemType Directory -Force $zdeps | Out-Null
    $zdir = Join-Path $zdeps "zig-aarch64-linux-$zv"
    if (-not (Test-Path "$zdir\zig")) {
        Invoke-WebRequest "https://ziglang.org/download/$zv/zig-aarch64-linux-$zv.tar.xz" -OutFile "$zdeps\zig-aarch64.tar.xz"
        tar -xf "$zdeps\zig-aarch64.tar.xz" -C $zdeps
        if ($LASTEXITCODE -or -not (Test-Path "$zdir\zig")) { throw 'could not unpack zig' }
    }
    $jl = Join-Path $out 'jnilibs_publish\arm64-v8a'
    New-Item -ItemType Directory -Force $jl | Out-Null
    Copy-Item "$zdir\zig" "$jl\libzig.so" -Force
    $aa = Join-Path $out 'apk_assets_publish'
    if (Test-Path $aa) { Remove-Item $aa -Recurse -Force }
    New-Item -ItemType Directory -Force "$aa\assets\vfpu", "$aa\font" | Out-Null
    Copy-Item (Join-Path $root 'runtime\assets\vfpu\*.dat') "$aa\assets\vfpu\"
    Copy-Item (Join-Path $root 'runtime\font\*.pgf') "$aa\font\"
    # zig is MIT licensed: its license text ships with the binary
    New-Item -ItemType Directory -Force "$aa\licenses" | Out-Null
    Copy-Item "$zdir\LICENSE" "$aa\licenses\zig-LICENSE.txt"
    $st = Join-Path $out 'publish_stage'
    if (Test-Path $st) { Remove-Item $st -Recurse -Force }
    # zig_lib.zip -> lib/{include, libc/include/{aarch64-linux-musl,generic-musl,any-linux-any}}
    New-Item -ItemType Directory -Force "$st\zl\lib\libc\include" | Out-Null
    Copy-Item "$zdir\lib\include" "$st\zl\lib\" -Recurse
    foreach ($d in 'aarch64-linux-musl', 'generic-musl', 'any-linux-any') { Copy-Item "$zdir\lib\libc\include\$d" "$st\zl\lib\libc\include\" -Recurse }
    Compress-Archive -Path "$st\zl\lib" -DestinationPath "$aa\zig_lib.zip" -Force
    # compile_kit.zip -> rt/** (runtime headers + game_glue.c) and game/ (hooks.txt, game_addrs.h,
    # mods_gen.c, mods_hooks.h): everything the generated code needs that does not come from the disc
    $rtsrc = Join-Path $root 'runtime\src\rt'
    Get-ChildItem $rtsrc -Recurse -Filter *.h | ForEach-Object {
        $rel = $_.FullName.Substring($rtsrc.Length + 1)
        $dst = Join-Path "$st\kit\rt" $rel
        New-Item -ItemType Directory -Force (Split-Path $dst) | Out-Null
        Copy-Item $_.FullName $dst
    }
    Copy-Item "$rtsrc\game_glue.c" "$st\kit\rt\"
    New-Item -ItemType Directory -Force "$st\kit\game" | Out-Null
    foreach ($f in 'hooks.txt', 'game_addrs.h', 'mods_gen.c', 'mods_hooks.h') { Copy-Item "$out\$f" "$st\kit\game\" }
    Compress-Archive -Path "$st\kit\rt", "$st\kit\game" -DestinationPath "$aa\compile_kit.zip" -Force
    # Kit id from the kit's CONTENTS (path + hash of each file), not the zip: Compress-Archive stores
    # timestamps, so hashing the zip changed the id on every build and made every app update rebuild
    # the game on the phone (~10 min) even when nothing the game code uses had changed.
    $kitRoot = "$st\kit"
    $manifest = (Get-ChildItem $kitRoot -Recurse -File | Sort-Object FullName | ForEach-Object {
        $_.FullName.Substring($kitRoot.Length + 1).Replace('\', '/') + ' ' + (Get-FileHash $_.FullName -Algorithm SHA256).Hash
    }) -join "`n"
    $sha = [System.Security.Cryptography.SHA256]::Create()
    $kitHash = -join ($sha.ComputeHash([System.Text.Encoding]::UTF8.GetBytes($manifest)) | ForEach-Object { $_.ToString('X2') })
    $id = 'publish-' + $kitHash.Substring(0, 12) + '-' + (Get-Content (Join-Path $root 'VERSION') -Raw).Trim()
    Set-Content "$aa\kit_version.txt" $id -Encoding ascii -NoNewline
    $files = Get-ChildItem $aa -Recurse -File | Where-Object { $_.Extension -ne '.zip' -and $_.Name -ne 't3b_assets.txt' -and $_.Name -ne 'kit_version.txt' } |
             ForEach-Object { $_.FullName.Substring($aa.Length + 1).Replace('\', '/') }
    Set-Content "$aa\t3b_assets.txt" (@($id) + $files) -Encoding ascii
    "apk assets (publish): $($files.Count) files + zig_lib.zip $([math]::Round((Get-Item "$aa\zig_lib.zip").Length / 1MB, 1)) MB + compile_kit.zip, id $id"
} else {
    $aa = Join-Path $out 'apk_assets'
    if (Test-Path $aa) { Remove-Item $aa -Recurse -Force }
    New-Item -ItemType Directory -Force "$aa\assets\vfpu", "$aa\font" | Out-Null
    Copy-Item "$out\image.bin" $aa
    $entry = (Get-Content "$out\launch.cfg" | Where-Object { $_ -match '^entry=' }) -replace '^entry=', ''
    Set-Content "$aa\launch_apk.cfg" "entry=$entry"
    Copy-Item (Join-Path $root 'runtime\assets\vfpu\*.dat') "$aa\assets\vfpu\"
    Copy-Item (Join-Path $root 'runtime\font\*.pgf') "$aa\font\"
    $files = Get-ChildItem $aa -Recurse -File | Where-Object { $_.Name -ne 't3b_assets.txt' -and $_.Name -ne 'launch_apk.cfg' } |
             ForEach-Object { $_.FullName.Substring($aa.Length + 1).Replace('\', '/') }
    $id = (Get-FileHash "$aa\image.bin" -Algorithm SHA256).Hash.Substring(0, 16) + '-' + (Get-Content (Join-Path $root 'VERSION') -Raw).Trim()
    Set-Content "$aa\t3b_assets.txt" (@($id) + $files) -Encoding ascii
    "apk assets: $($files.Count) files, id $id"
}

# 4. Gradle (native deps downloaded once into android/deps, which git ignores)
$deps = Join-Path $root 'android\deps'
New-Item -ItemType Directory -Force $deps | Out-Null
if (-not (Test-Path "$deps\SDL3-3.4.20\CMakeLists.txt")) {
    Invoke-WebRequest https://github.com/libsdl-org/SDL/releases/download/release-3.4.20/SDL3-3.4.20.tar.gz -OutFile "$deps\SDL3.tar.gz"
    tar -xzf "$deps\SDL3.tar.gz" -C $deps
    if ($LASTEXITCODE) { throw 'could not unpack SDL3' }
}
if (-not (Test-Path "$deps\xxhash.h")) {
    Invoke-WebRequest https://raw.githubusercontent.com/Cyan4973/xxHash/v0.8.3/xxhash.h -OutFile "$deps\xxhash.h"
}
$env:ANDROID_HOME = "$env:LOCALAPPDATA\Android\Sdk"
# Android Studio brings its own Java and adb: use them when the system has none
if (-not $env:JAVA_HOME) {
    foreach ($j in "$env:ProgramFiles\Android\Android Studio\jbr", "$env:LOCALAPPDATA\Programs\Android Studio\jbr") {
        if (Test-Path "$j\bin\java.exe") { $env:JAVA_HOME = $j; break }
    }
}
if (-not (Get-Command adb -ErrorAction SilentlyContinue) -and (Test-Path "$env:ANDROID_HOME\platform-tools\adb.exe")) {
    $env:Path = "$env:ANDROID_HOME\platform-tools;$env:Path"
}
$task = if ($Debug) { 'assembleDebug' } else { 'assembleRelease' }
Push-Location (Join-Path $root 'android')
try { & .\gradlew.bat $task "-Pt3bGame=$Game" "-Pt3bPublish=$(if ($Publish) { 'true' } else { 'false' })" --console=plain; if ($LASTEXITCODE) { throw 'gradle failed' } }
finally { Pop-Location }
$variant = if ($Debug) { 'debug' } else { 'release' }
$apk = Get-ChildItem (Join-Path $root "android\app\build\outputs\apk\$variant") -Filter *.apk | Select-Object -First 1
"APK: $($apk.FullName) ($([math]::Round($apk.Length / 1MB, 1)) MB)"

# 5. install
$adbArgs = if ($Device) { @('-s', $Device) } else { @() }
if ($Install) {
    adb @adbArgs install -r $apk.FullName
    if ($LASTEXITCODE) { throw 'adb install failed' }
}
if ($PushIso) {
    $dst = '/sdcard/Android/data/org.t3brecomp.port/files/'
    adb @adbArgs shell mkdir -p $dst
    adb @adbArgs push $Iso ($dst + (Split-Path $Iso -Leaf))
    if ($LASTEXITCODE) { throw 'adb push of the disc image failed' }
}
