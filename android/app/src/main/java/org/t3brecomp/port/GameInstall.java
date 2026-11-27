package org.t3brecomp.port;

import android.app.ActivityManager;
import android.content.ContentResolver;
import android.content.Context;
import android.content.pm.PackageInfo;
import android.content.pm.PackageManager;
import android.content.res.AssetFileDescriptor;
import android.content.res.AssetManager;
import android.database.Cursor;
import android.net.Uri;
import android.os.StatFs;
import android.provider.OpenableColumns;

import org.t3brecomp.port.recomp.RecompCli;

import java.io.BufferedInputStream;
import java.io.BufferedReader;
import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.InputStreamReader;
import java.io.RandomAccessFile;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.StandardCopyOption;
import java.util.ArrayDeque;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Collections;
import java.util.Deque;
import java.util.HashSet;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.Set;
import java.util.concurrent.atomic.AtomicBoolean;
import java.util.concurrent.atomic.AtomicInteger;
import java.util.concurrent.atomic.AtomicReference;
import java.util.zip.ZipEntry;
import java.util.zip.ZipInputStream;

import dalvik.system.BaseDexClassLoader;

/**
 * On-device installation pipeline for -Publish APKs:
 * checks whether the game is already installed, copies the player's ISO,
 * decrypts EBOOT.BIN, generates C chunks via {@link RecompCli}, extracts the
 * bundled zig compiler + kit, compiles the chunks in parallel, and links libgame.so.
 */
public final class GameInstall {
    public static final long GAME_BASE = 0x08804000L;
    private static final long GB = 1024L * 1024L * 1024L;
    private static final long MB = 1024L * 1024L;
    private static final String TARGET_DISC_DASH = "ULUS-10567";
    private static final String TARGET_DISC_NODASH = "ULUS10567";

    private static volatile boolean sNativeLoaded = false;

    /** Bumped by ImportService on each low-memory trim request from Android. */
    public static final AtomicInteger sMemPressure = new AtomicInteger(0);
    /** Free RAM needed before starting one more zig job: 1.0 GB reserve + 0.6 GB per job. */
    private static final long START_MIN_AVAIL = GB + (long) (0.6 * GB);
    /** Chunk size used on the phone (1 MB, see SplitRecomp). The PC keeps 4 MB. */
    public static final double PHONE_CHUNK_MB = 1.0;

    private GameInstall() {}

    public static boolean isPt() {
        return "pt".equals(Locale.getDefault().getLanguage());
    }

    public static String L(String pt, String en) {
        return isPt() ? pt : en;
    }

    // ---------------------------------------------------------------- exception & state types

    public static final class InstallException extends Exception {
        public final boolean retryable;
        public final String detail;

        public InstallException(String message, String detail, boolean retryable) {
            super(message);
            this.detail = detail;
            this.retryable = retryable;
        }
    }

    public static final class CancelledException extends Exception {
        public CancelledException() {
            super("cancelled");
        }
    }

    public interface CancelSignal {
        boolean isCancelled();
    }

    public interface CopyProgress {
        void onBytes(long copied, long total);
    }

    public interface CompileProgress {
        /** etaMs < 0 means "not measured yet". */
        void onChunk(int done, int total, int running, long etaMs);
    }

    public static final class ProcessTracker {
        private final Set<Process> active = new HashSet<>();

        public void add(Process p) {
            synchronized (active) {
                active.add(p);
            }
        }

        public void remove(Process p) {
            synchronized (active) {
                active.remove(p);
            }
        }

        public void killAll() {
            List<Process> copy;
            synchronized (active) {
                copy = new ArrayList<>(active);
            }
            for (int i = 0; i < copy.size(); i++) {
                try {
                    copy.get(i).destroyForcibly();
                } catch (Throwable ignored) {}
            }
        }
    }

    public static final class ResumeInfo {
        public final boolean hasIso;
        public final boolean hasElf;
        public final boolean hasRecomp;
        public final int compiledObjs;
        public final int totalExpectedObjs;

        public ResumeInfo(boolean hasIso, boolean hasElf, boolean hasRecomp, int compiledObjs, int totalExpectedObjs) {
            this.hasIso = hasIso;
            this.hasElf = hasElf;
            this.hasRecomp = hasRecomp;
            this.compiledObjs = compiledObjs;
            this.totalExpectedObjs = totalExpectedObjs;
        }

        public boolean hasWorkProgress() {
            return hasIso && (hasElf || hasRecomp || compiledObjs > 0);
        }
    }

    // ---------------------------------------------------------------- paths & checks

    public static File gameDir(Context ctx) {
        return new File(ctx.getFilesDir(), "game");
    }

    public static File workDir(Context ctx) {
        return new File(gameDir(ctx), "work");
    }

    public static File genDir(Context ctx) {
        return new File(workDir(ctx), "gen");
    }

    public static File objsDir(Context ctx) {
        return new File(workDir(ctx), "objs");
    }

    public static File kitDir(Context ctx) {
        return new File(gameDir(ctx), "kit");
    }

    public static File zigRootDir(Context ctx) {
        return new File(ctx.getFilesDir(), "zig");
    }

    public static File zigLibDir(Context ctx) {
        return new File(zigRootDir(ctx), "lib");
    }

    public static File zigCacheDir(Context ctx) {
        return new File(ctx.getCacheDir(), "zigcache");
    }

    public static File zigTmpDir(Context ctx) {
        return new File(ctx.getCacheDir(), "zigtmp");
    }

    public static File zigExecutable(Context ctx) {
        return new File(ctx.getApplicationInfo().nativeLibraryDir, "libzig.so");
    }

    public static File isoFile(Context ctx) {
        File ext = ctx.getExternalFilesDir(null);
        return ext == null ? null : new File(ext, "t3b.iso");
    }

    public static synchronized void ensureNativeLoaded() {
        if (sNativeLoaded) return;
        System.loadLibrary("SDL3");
        System.loadLibrary("main");
        sNativeLoaded = true;
    }

    public static boolean hasZigCompiler(Context ctx) {
        File zig = zigExecutable(ctx);
        return zig.isFile() && zig.canExecute();
    }

    public static boolean hasBundledGame(Context ctx) {
        File nativeGame = new File(ctx.getApplicationInfo().nativeLibraryDir, "libgame.so");
        if (nativeGame.isFile()) return true;
        ClassLoader cl = ctx.getClassLoader();
        if (cl instanceof BaseDexClassLoader) {
            try {
                if (((BaseDexClassLoader) cl).findLibrary("game") != null) return true;
            } catch (Throwable ignored) {}
        }
        return !hasZigCompiler(ctx) && assetExists(ctx, "launch_apk.cfg");
    }

    public static boolean assetExists(Context ctx, String name) {
        try (InputStream is = ctx.getAssets().open(name)) {
            return true;
        } catch (IOException e) {
            return false;
        }
    }

    public static String readKitVersion(Context ctx) {
        try (InputStream is = ctx.getAssets().open("kit_version.txt")) {
            byte[] buf = readAllBytes(is);
            return new String(buf, StandardCharsets.UTF_8).trim();
        } catch (IOException e) {
            return "";
        }
    }

    public static long getAppVersionCode(Context ctx) {
        try {
            PackageInfo pi = ctx.getPackageManager().getPackageInfo(ctx.getPackageName(), 0);
            return pi.getLongVersionCode();
        } catch (PackageManager.NameNotFoundException e) {
            return 0L;
        }
    }

    /** Bump when the compile flags change (they are not part of the kit) to force one rebuild. */
    private static final String COMPILE_REV = "c1";

    /** What ok.txt must hold for the built game to be reused. Only the compile kit (runtime
     *  headers, hooks; its id changes when they do) and the compile flags matter: an app update
     *  that changes neither keeps the game and opens it directly, without a new 10 min build. */
    public static String expectedOkMarker(Context ctx) {
        return COMPILE_REV + ":" + readKitVersion(ctx);
    }

    public static boolean isGameInstalled(Context ctx) {
        File g = gameDir(ctx);
        File so = new File(g, "libgame.so");
        File img = new File(g, "image.bin");
        File entry = new File(g, "launch_entry.txt");
        File ok = new File(g, "ok.txt");
        if (!so.isFile() || so.length() == 0) return false;
        if (!img.isFile() || img.length() == 0) return false;
        if (!entry.isFile() || entry.length() == 0) return false;
        if (!ok.isFile()) return false;
        String got = readTextFile(ok);
        return got != null && got.trim().equals(expectedOkMarker(ctx));
    }

    public static boolean canLaunchGameDirectly(Context ctx) {
        return hasBundledGame(ctx) || isGameInstalled(ctx);
    }

    public static ResumeInfo getResumeInfo(Context ctx) {
        File iso = isoFile(ctx);
        boolean hasIso = iso != null && iso.isFile() && iso.length() > 1024 * 1024;
        File work = workDir(ctx);
        File elf = new File(work, "eboot.elf");
        boolean hasElf = elf.isFile() && elf.length() > 0;
        String kitVer = readKitVersion(ctx);
        File recompOk = new File(work, "recomp.ok");
        String okStr = readTextFile(recompOk);
        boolean hasRecomp = okStr != null && okStr.trim().equals(kitVer)
                && new File(work, "image.bin").isFile()
                && new File(work, "launch_entry.txt").isFile()
                && new File(genDir(ctx), "recomp_tail.c").isFile();
        int objs = 0;
        int total = 0;
        File objsDir = objsDir(ctx);
        if (objsDir.isDirectory()) {
            File[] oFiles = objsDir.listFiles();
            if (oFiles != null) {
                for (int i = 0; i < oFiles.length; i++) {
                    String n = oFiles[i].getName();
                    if (n.endsWith(".o") && oFiles[i].length() > 0) objs++;
                }
            }
        }
        File gen = genDir(ctx);
        if (gen.isDirectory()) {
            File[] cFiles = gen.listFiles();
            if (cFiles != null) {
                for (int i = 0; i < cFiles.length; i++) {
                    String n = cFiles[i].getName();
                    if (n.startsWith("recomp_") && n.endsWith(".c")) total++;
                }
            }
            if (total > 0) total += 2; // game_glue.c + mods_gen.c
        }
        return new ResumeInfo(hasIso, hasElf, hasRecomp, objs, total);
    }

    // ---------------------------------------------------------------- space & ISO checks

    public static long queryUriSize(Context ctx, Uri uri) {
        ContentResolver cr = ctx.getContentResolver();
        try (Cursor c = cr.query(uri, new String[] { OpenableColumns.SIZE }, null, null, null)) {
            if (c != null && c.moveToFirst()) {
                int idx = c.getColumnIndex(OpenableColumns.SIZE);
                if (idx >= 0 && !c.isNull(idx)) {
                    long sz = c.getLong(idx);
                    if (sz > 0) return sz;
                }
            }
        } catch (Throwable ignored) {}
        try (AssetFileDescriptor afd = cr.openAssetFileDescriptor(uri, "r")) {
            if (afd != null && afd.getLength() > 0) return afd.getLength();
        } catch (Throwable ignored) {}
        return -1L;
    }

    private static long availableBytes(File dir) {
        File target = dir;
        while (target != null && !target.exists()) {
            target = target.getParentFile();
        }
        if (target == null) return 0L;
        StatFs fs = new StatFs(target.getAbsolutePath());
        return fs.getAvailableBytes();
    }

    /** Text shown under the compile step: time left and how many jobs run now. */
    public static String compileDetail(long etaMs, int running) {
        String eta;
        if (etaMs < 0) {
            eta = L("calculando tempo...", "calculating time...");
        } else {
            long min = (etaMs + 59999L) / 60000L;
            if (min <= 1) {
                eta = L("faltam menos de 1 min", "less than 1 min left");
            } else {
                eta = L("faltam ~" + min + " min", "about " + min + " min left");
            }
        }
        if (running <= 0) return eta;
        return eta + ", " + running + " " + L("ao mesmo tempo", "at a time");
    }

    public static String formatSize(long bytes) {
        if (bytes >= GB) {
            return String.format(Locale.US, "%.1f GB", bytes / (double) GB);
        }
        return String.format(Locale.US, "%.0f MB", bytes / (double) MB);
    }

    public static void checkFreeSpaceForCopy(Context ctx, long isoSize) throws InstallException {
        File extDir = ctx.getExternalFilesDir(null);
        if (extDir == null) {
            throw new InstallException(
                    L("Pasta de armazenamento externo indisponivel.", "External storage folder is unavailable."),
                    null, true);
        }
        extDir.mkdirs();
        File filesDir = ctx.getFilesDir();
        filesDir.mkdirs();

        long estIso = isoSize > 0 ? isoSize : (1500L * MB);
        File existingIso = new File(extDir, "t3b.iso");
        long reclaimable = existingIso.isFile() ? existingIso.length() : 0L;

        long extAvail = availableBytes(extDir) + reclaimable;
        long intAvail = availableBytes(filesDir);
        long neededTotal = estIso + 3L * GB;

        // When extDir and filesDir share the same volume, both numbers are essentially equal.
        if (Math.abs((extAvail - reclaimable) - intAvail) < 64L * MB) {
            if (extAvail < neededTotal) {
                throw new InstallException(
                        L("Espaco livre insuficiente. Precisa de cerca de " + formatSize(neededTotal)
                                + " livres (disponivel: " + formatSize(extAvail) + ").",
                          "Not enough free space. Need about " + formatSize(neededTotal)
                                + " free (available: " + formatSize(extAvail) + ")."),
                        null, true);
            }
        } else {
            if (extAvail < estIso + 128L * MB || intAvail < 3L * GB) {
                throw new InstallException(
                        L("Espaco livre insuficiente. Precisa de " + formatSize(estIso) + " na memoria externa e 3.0 GB na interna (disponivel: "
                                + formatSize(extAvail) + " / " + formatSize(intAvail) + ").",
                          "Not enough free space. Need " + formatSize(estIso) + " on external storage and 3.0 GB on internal storage (available: "
                                + formatSize(extAvail) + " / " + formatSize(intAvail) + ")."),
                        null, true);
            }
        }
    }

    public static void checkFreeSpaceForResume(Context ctx, ResumeInfo info) throws InstallException {
        File filesDir = ctx.getFilesDir();
        filesDir.mkdirs();
        long intAvail = availableBytes(filesDir);
        long need;
        if (!info.hasRecomp) {
            need = 2800L * MB;
        } else if (info.totalExpectedObjs > 0 && info.compiledObjs >= info.totalExpectedObjs) {
            need = 400L * MB;
        } else {
            need = 1500L * MB;
        }
        if (intAvail < need) {
            throw new InstallException(
                    L("Espaco livre insuficiente para continuar. Precisa de cerca de " + formatSize(need)
                            + " livres (disponivel: " + formatSize(intAvail) + ").",
                      "Not enough free space to resume. Need about " + formatSize(need)
                            + " free (available: " + formatSize(intAvail) + ")."),
                    null, true);
        }
    }

    // ---------------------------------------------------------------- step 1: copy ISO

    public static File copyIsoFromUri(
            Context ctx,
            Uri uri,
            CancelSignal cancel,
            CopyProgress progress) throws InstallException, CancelledException {
        File extDir = ctx.getExternalFilesDir(null);
        if (extDir == null) {
            throw new InstallException(
                    L("Pasta de armazenamento externo indisponivel.", "External storage folder is unavailable."),
                    null, true);
        }
        extDir.mkdirs();

        long knownSize = queryUriSize(ctx, uri);
        checkFreeSpaceForCopy(ctx, knownSize);

        File finalIso = new File(extDir, "t3b.iso");
        File tmpIso = new File(extDir, "t3b.iso.tmp");
        if (tmpIso.exists()) tmpIso.delete();

        // Remove previous incomplete work when importing a new ISO
        deleteRecursive(workDir(ctx));

        final long headerScanLimit = 8L * MB;
        ByteArrayOutputStream headerScan = new ByteArrayOutputStream(65536);
        boolean pvdChecked = false;
        boolean headerChecked = false;

        byte[] buf = new byte[256 * 1024];
        long copied = 0L;
        try (InputStream in = ctx.getContentResolver().openInputStream(uri)) {
            if (in == null) {
                throw new InstallException(
                        L("Nao foi possivel abrir o arquivo selecionado.", "Could not open the selected file."),
                        null, true);
            }
            try (FileOutputStream out = new FileOutputStream(tmpIso)) {
                int n;
                while ((n = in.read(buf)) != -1) {
                    if (cancel != null && cancel.isCancelled()) {
                        throw new CancelledException();
                    }
                    out.write(buf, 0, n);
                    copied += n;

                    if (headerScan.size() < headerScanLimit) {
                        int keep = (int) Math.min(n, headerScanLimit - headerScan.size());
                        headerScan.write(buf, 0, keep);
                        byte[] hb = headerScan.toByteArray();
                        if (!pvdChecked && hb.length >= 32774) {
                            pvdChecked = true;
                            if (!hasCd001Signature(hb)) {
                                throw new InstallException(wrongIsoMessage(),
                                        "ISO9660 CD001 signature missing", false);
                            }
                        }
                        if (!headerChecked && hb.length >= headerScanLimit) {
                            headerChecked = true;
                            checkDiscHeaderBytes(hb);
                        }
                    }

                    if (progress != null) {
                        progress.onBytes(copied, knownSize);
                    }
                }
                out.getFD().sync();
            }
        } catch (CancelledException e) {
            tmpIso.delete();
            throw e;
        } catch (InstallException e) {
            tmpIso.delete();
            throw e;
        } catch (IOException e) {
            tmpIso.delete();
            throw new InstallException(
                    L("Erro ao copiar o arquivo ISO.", "Failed to copy the ISO file."),
                    e.getMessage(), true);
        }

        byte[] hb = headerScan.toByteArray();
        if (!pvdChecked) {
            if (hb.length < 32774 || !hasCd001Signature(hb)) {
                tmpIso.delete();
                throw new InstallException(wrongIsoMessage(), "ISO9660 CD001 signature missing", false);
            }
        }
        if (!headerChecked) {
            try {
                checkDiscHeaderBytes(hb);
            } catch (InstallException e) {
                tmpIso.delete();
                throw e;
            }
        }

        if (finalIso.exists() && !finalIso.delete()) {
            tmpIso.delete();
            throw new InstallException(
                    L("Nao foi possivel substituir o arquivo t3b.iso anterior.", "Could not replace previous t3b.iso."),
                    null, true);
        }
        if (!tmpIso.renameTo(finalIso)) {
            tmpIso.delete();
            throw new InstallException(
                    L("Nao foi possivel salvar t3b.iso.", "Could not save t3b.iso."),
                    null, true);
        }

        // If UMD_DATA.BIN wasn't inside the first 8 MB, inspect it via ISO9660 directory lookup
        if (!containsAscii(hb, TARGET_DISC_DASH) && !containsAscii(hb, TARGET_DISC_NODASH)) {
            String discId = readUmdDataIdFromIso(finalIso);
            if (discId != null && !discId.contains(TARGET_DISC_DASH) && !discId.contains(TARGET_DISC_NODASH)) {
                finalIso.delete();
                throw new InstallException(wrongIsoMessage(), "Disc ID: " + discId, false);
            }
        }

        return finalIso;
    }

    public static String wrongIsoMessage() {
        return L("Esta ISO nao e do The 3rd Birthday (ULUS10567) ou esta danificada",
                 "This ISO is not The 3rd Birthday (ULUS10567) or is damaged");
    }

    private static boolean hasCd001Signature(byte[] b) {
        int off = 16 * 2048 + 1;
        return b.length >= off + 5
                && b[off] == 'C' && b[off + 1] == 'D' && b[off + 2] == '0'
                && b[off + 3] == '0' && b[off + 4] == '1';
    }

    private static void checkDiscHeaderBytes(byte[] hb) throws InstallException {
        if (containsAscii(hb, TARGET_DISC_DASH) || containsAscii(hb, TARGET_DISC_NODASH)) {
            return;
        }
        // Check if another PSP disc ID is clearly present in the first 8 MB (e.g. ULJM-05753 / ULES-01513)
        String other = findOtherPspDiscId(hb);
        if (other != null) {
            throw new InstallException(wrongIsoMessage(), "Found disc ID: " + other, false);
        }
    }

    private static boolean containsAscii(byte[] hay, String needle) {
        byte[] n = needle.getBytes(StandardCharsets.US_ASCII);
        outer:
        for (int i = 0; i <= hay.length - n.length; i++) {
            if (hay[i] != n[0]) continue;
            for (int j = 1; j < n.length; j++) {
                if (hay[i + j] != n[j]) continue outer;
            }
            return true;
        }
        return false;
    }

    private static String findOtherPspDiscId(byte[] hb) {
        String[] prefixes = { "ULUS-", "ULES-", "ULJM-", "ULJS-", "UCUS-", "UCES-", "NPJH-", "NPUH-", "NPEH-" };
        for (int p = 0; p < prefixes.length; p++) {
            byte[] pre = prefixes[p].getBytes(StandardCharsets.US_ASCII);
            for (int i = 0; i <= hb.length - 10; i++) {
                boolean match = true;
                for (int j = 0; j < pre.length; j++) {
                    if (hb[i + j] != pre[j]) { match = false; break; }
                }
                if (!match) continue;
                boolean digits = true;
                for (int j = 5; j < 10; j++) {
                    byte c = hb[i + j];
                    if (c < '0' || c > '9') { digits = false; break; }
                }
                if (digits) {
                    String found = new String(hb, i, 10, StandardCharsets.US_ASCII);
                    if (!TARGET_DISC_DASH.equals(found)) return found;
                }
            }
        }
        return null;
    }

    private static String readUmdDataIdFromIso(File iso) {
        try (RandomAccessFile raf = new RandomAccessFile(iso, "r")) {
            byte[] pvd = new byte[2048];
            raf.seek(16L * 2048L);
            raf.readFully(pvd);
            if (pvd[1] != 'C' || pvd[2] != 'D' || pvd[3] != '0' || pvd[4] != '0' || pvd[5] != '1') {
                return null;
            }
            long rootLba = u32le(pvd, 156 + 2);
            int rootSize = (int) Math.min(256 * 1024L, u32le(pvd, 156 + 10));
            if (rootSize <= 0) return null;
            byte[] dir = new byte[rootSize];
            raf.seek(rootLba * 2048L);
            raf.readFully(dir);
            int o = 0;
            while (o < rootSize) {
                int len = dir[o] & 0xFF;
                if (len == 0) {
                    o = ((o / 2048) + 1) * 2048;
                    continue;
                }
                if (len < 33 || o + len > rootSize) break;
                int nl = dir[o + 32] & 0xFF;
                if (33 + nl <= len && nl > 0) {
                    String name = new String(dir, o + 33, nl, StandardCharsets.US_ASCII);
                    int semi = name.indexOf(';');
                    if (semi >= 0) name = name.substring(0, semi);
                    if ("UMD_DATA.BIN".equalsIgnoreCase(name)) {
                        long lba = u32le(dir, o + 2);
                        int sz = (int) Math.min(128, u32le(dir, o + 10));
                        if (sz > 0) {
                            byte[] umd = new byte[sz];
                            raf.seek(lba * 2048L);
                            raf.readFully(umd);
                            return new String(umd, StandardCharsets.US_ASCII);
                        }
                    }
                }
                o += len;
            }
        } catch (Throwable ignored) {}
        return null;
    }

    private static long u32le(byte[] b, int off) {
        return (b[off] & 0xFFL)
                | ((b[off + 1] & 0xFFL) << 8)
                | ((b[off + 2] & 0xFFL) << 16)
                | ((b[off + 3] & 0xFFL) << 24);
    }

    // ---------------------------------------------------------------- step 2: decrypt

    public static File decryptEboot(File isoFile, File workDir, CancelSignal cancel)
            throws InstallException, CancelledException {
        workDir.mkdirs();
        File outElf = new File(workDir, "eboot.elf");
        if (outElf.isFile() && outElf.length() > 0) {
            return outElf;
        }
        if (cancel != null && cancel.isCancelled()) throw new CancelledException();

        ensureNativeLoaded();
        File tmpElf = new File(workDir, "eboot.elf.tmp");
        if (tmpElf.exists()) tmpElf.delete();

        String err = NativeTools.decryptEboot(isoFile.getAbsolutePath(), tmpElf.getAbsolutePath());
        if (cancel != null && cancel.isCancelled()) {
            tmpElf.delete();
            throw new CancelledException();
        }
        if (err != null) {
            tmpElf.delete();
            // Wrong/damaged ISO should not be kept for resume
            isoFile.delete();
            throw new InstallException(wrongIsoMessage(), err, false);
        }
        if (!tmpElf.isFile() || tmpElf.length() == 0 || !tmpElf.renameTo(outElf)) {
            tmpElf.delete();
            throw new InstallException(
                    L("Falha ao gravar eboot.elf.", "Failed to write eboot.elf."),
                    null, true);
        }
        return outElf;
    }

    // ---------------------------------------------------------------- step 3: extract zig_lib & compile_kit

    public static void extractAssetsIfNeeded(Context ctx, String kitVersion, CancelSignal cancel)
            throws InstallException, CancelledException {
        File zigRoot = zigRootDir(ctx);
        File zigMarker = new File(zigRoot, ".kit_version");
        String haveZig = readTextFile(zigMarker);
        if (haveZig == null || !haveZig.trim().equals(kitVersion) || !new File(zigLibDir(ctx), "include").isDirectory()) {
            deleteRecursive(zigLibDir(ctx));
            zigMarker.delete();
            extractZipAsset(ctx, "zig_lib.zip", zigRoot, cancel);
            if (!new File(zigLibDir(ctx), "include").isDirectory()) {
                throw new InstallException(
                        L("zig_lib.zip invalido no APK.", "Invalid zig_lib.zip in APK."),
                        null, false);
            }
            writeTextFile(zigMarker, kitVersion);
        }

        File kit = kitDir(ctx);
        File kitMarker = new File(kit, ".kit_version");
        String haveKit = readTextFile(kitMarker);
        if (haveKit == null || !haveKit.trim().equals(kitVersion)
                || !new File(kit, "game/hooks.txt").isFile()
                || !new File(kit, "rt/game_glue.c").isFile()) {
            // If the kit changed, invalidate previously generated code & objects so headers match
            deleteRecursive(new File(workDir(ctx), "objs"));
            new File(workDir(ctx), "recomp.ok").delete();
            deleteRecursive(kit);
            extractZipAsset(ctx, "compile_kit.zip", kit, cancel);
            if (!new File(kit, "game/hooks.txt").isFile() || !new File(kit, "rt/game_glue.c").isFile()) {
                throw new InstallException(
                        L("compile_kit.zip invalido no APK.", "Invalid compile_kit.zip in APK."),
                        null, false);
            }
            writeTextFile(kitMarker, kitVersion);
        }
    }

    private static void extractZipAsset(Context ctx, String assetName, File destDir, CancelSignal cancel)
            throws InstallException, CancelledException {
        destDir.mkdirs();
        String canonicalBase;
        try {
            canonicalBase = destDir.getCanonicalPath() + File.separator;
        } catch (IOException e) {
            throw new InstallException(
                    L("Erro ao preparar pasta de extracao.", "Failed to prepare extraction folder."),
                    e.getMessage(), true);
        }

        AssetManager am = ctx.getAssets();
        byte[] buf = new byte[64 * 1024];
        try (ZipInputStream zis = new ZipInputStream(new BufferedInputStream(am.open(assetName), 65536))) {
            ZipEntry entry;
            while ((entry = zis.getNextEntry()) != null) {
                if (cancel != null && cancel.isCancelled()) {
                    throw new CancelledException();
                }
                String name = entry.getName().replace('\\', '/');
                while (name.startsWith("/")) name = name.substring(1);
                if (name.isEmpty()) {
                    zis.closeEntry();
                    continue;
                }
                File out = new File(destDir, name);
                if (!out.getCanonicalPath().startsWith(canonicalBase)) {
                    throw new IOException("Illegal zip entry: " + name);
                }
                if (entry.isDirectory()) {
                    out.mkdirs();
                } else {
                    File parent = out.getParentFile();
                    if (parent != null) parent.mkdirs();
                    try (FileOutputStream fos = new FileOutputStream(out)) {
                        int n;
                        while ((n = zis.read(buf)) != -1) {
                            if (cancel != null && cancel.isCancelled()) {
                                throw new CancelledException();
                            }
                            fos.write(buf, 0, n);
                        }
                    }
                }
                zis.closeEntry();
            }
        } catch (CancelledException e) {
            throw e;
        } catch (IOException e) {
            throw new InstallException(
                    L("Erro ao extrair " + assetName + ".", "Failed to extract " + assetName + "."),
                    e.getMessage(), true);
        }
    }

    // ---------------------------------------------------------------- step 4: Java recomp

    public static void runRecomp(
            File elfFile,
            File hooksFile,
            File workDir,
            String kitVersion,
            RecompCli.ProgressListener progress,
            CancelSignal cancel) throws InstallException, CancelledException {
        File okFile = new File(workDir, "recomp.ok");
        String haveOk = readTextFile(okFile);
        if (haveOk != null && haveOk.trim().equals(kitVersion)
                && new File(workDir, "image.bin").isFile()
                && new File(workDir, "launch_entry.txt").isFile()
                && new File(new File(workDir, "gen"), "recomp_tail.c").isFile()) {
            return;
        }
        okFile.delete();
        if (cancel != null && cancel.isCancelled()) throw new CancelledException();

        // Chunk size changed: old chunks/objects would not match the new generated files.
        deleteRecursive(new File(workDir, "gen"));
        deleteRecursive(new File(workDir, "objs"));

        try {
            RecompCli.runAll(
                    elfFile.toPath(),
                    GAME_BASE,
                    hooksFile.toPath(),
                    workDir.toPath(),
                    progress,
                    PHONE_CHUNK_MB);
        } catch (IOException e) {
            if (cancel != null && cancel.isCancelled()) {
                throw new CancelledException();
            }
            throw new InstallException(
                    L("Erro ao gerar codigo C do jogo.", "Failed to generate game C code."),
                    e.getMessage(), true);
        } catch (RuntimeException e) {
            if (cancel != null && cancel.isCancelled()) {
                throw new CancelledException();
            }
            throw new InstallException(
                    L("Erro inesperado no recompilador.", "Unexpected recompiler error."),
                    e.getMessage(), true);
        }

        if (cancel != null && cancel.isCancelled()) throw new CancelledException();
        writeTextFile(okFile, kitVersion);
    }

    // ---------------------------------------------------------------- step 5: zig cc compile

    public static List<File> compileAll(
            Context ctx,
            File workDir,
            File kitDir,
            CancelSignal cancel,
            ProcessTracker tracker,
            CompileProgress progress) throws InstallException, CancelledException {
        File zigExe = zigExecutable(ctx);
        if (!zigExe.isFile() || !zigExe.canExecute()) {
            throw new InstallException(
                    L("Compilador ausente (libzig.so nao encontrado; este APK nao e do modo -Publish).",
                      "Compiler missing (libzig.so not found; this is not a -Publish APK)."),
                    null, false);
        }

        File genDir = new File(workDir, "gen");
        File objsDir = new File(workDir, "objs");
        objsDir.mkdirs();
        File zigLib = zigLibDir(ctx);
        File zigCache = zigCacheDir(ctx);
        File zigTmp = zigTmpDir(ctx);
        zigCache.mkdirs();
        zigTmp.mkdirs();

        // Clean stale .o.tmp files from an interrupted run
        File[] existingObjs = objsDir.listFiles();
        if (existingObjs != null) {
            for (int i = 0; i < existingObjs.length; i++) {
                if (existingObjs[i].getName().endsWith(".o.tmp")) {
                    existingObjs[i].delete();
                }
            }
        }

        List<File> sources = new ArrayList<>();
        File[] genFiles = genDir.listFiles();
        if (genFiles != null) {
            List<File> chunks = new ArrayList<>();
            for (int i = 0; i < genFiles.length; i++) {
                File f = genFiles[i];
                if (f.isFile() && f.getName().endsWith(".c")) {
                    chunks.add(f);
                }
            }
            Collections.sort(chunks, (a, b) -> a.getName().compareTo(b.getName()));
            sources.addAll(chunks);
        }
        File glueC = new File(kitDir, "rt/game_glue.c");
        File modsC = new File(kitDir, "game/mods_gen.c");
        if (!glueC.isFile() || !modsC.isFile() || sources.isEmpty()) {
            throw new InstallException(
                    L("Arquivos de codigo C ausentes para compilacao.", "Missing C source files for compilation."),
                    null, true);
        }
        sources.add(glueC);
        sources.add(modsC);

        final List<File> allObjs = new ArrayList<>(sources.size());
        final List<File> pendingSrc = new ArrayList<>();
        final List<File> pendingObj = new ArrayList<>();
        int alreadyDone = 0;
        for (int i = 0; i < sources.size(); i++) {
            File src = sources.get(i);
            String baseName = src.getName();
            if (baseName.endsWith(".c")) baseName = baseName.substring(0, baseName.length() - 2);
            File obj = new File(objsDir, baseName + ".o");
            allObjs.add(obj);
            if (obj.isFile() && obj.length() > 0) {
                alreadyDone++;
            } else {
                pendingSrc.add(src);
                pendingObj.add(obj);
            }
        }

        final int totalCount = sources.size();
        final CompileSched s = new CompileSched(totalCount, alreadyDone, pendingSrc.size());
        final int cores = Math.max(1, Runtime.getRuntime().availableProcessors());
        final int maxJobs = Math.max(1, Math.min(Math.min(cores, 8), pendingSrc.size()));
        s.target = maxJobs;
        final ActivityManager am = (ActivityManager) ctx.getSystemService(Context.ACTIVITY_SERVICE);
        if (progress != null) {
            progress.onChunk(alreadyDone, totalCount, 0, -1L);
        }
        if (pendingSrc.isEmpty()) {
            return allObjs;
        }

        final String incWinCompat = new File(kitDir, "rt/platform/win_compat.h").getAbsolutePath();
        final String incRt = "-I" + new File(kitDir, "rt").getAbsolutePath();
        final String incPlatform = "-I" + new File(kitDir, "rt/platform").getAbsolutePath();
        final String incGame = "-I" + new File(kitDir, "game").getAbsolutePath();
        final String incGen = "-I" + genDir.getAbsolutePath();

        List<Thread> workers = new ArrayList<>(maxJobs);
        for (int w = 0; w < maxJobs; w++) {
            Thread t = new Thread(() -> {
                while (true) {
                    int idx;
                    int doneNow;
                    int runningNow;
                    long etaNow;
                    synchronized (s.lock) {
                        idx = s.waitForSlot(am, cancel);
                        doneNow = s.doneCount;
                        runningNow = s.running;
                        etaNow = s.etaMs();
                    }
                    if (idx < 0) break;
                    if (progress != null) {
                        progress.onChunk(doneNow, totalCount, runningNow, etaNow);
                    }

                    File src = pendingSrc.get(idx);
                    File obj = pendingObj.get(idx);
                    File tmpObj = new File(objsDir, obj.getName() + ".tmp");
                    if (tmpObj.exists()) tmpObj.delete();

                    List<String> cmd = Arrays.asList(
                            zigExe.getAbsolutePath(),
                            "cc",
                            "-target", "aarch64-linux-musl",
                            "-c",
                            "-O2",
                            "-fPIC",
                            "-fno-strict-aliasing",
                            "-foptimize-sibling-calls",
                            "-fno-math-errno",
                            "-w",
                            "-std=gnu11",
                            "-DSR_SDL3VK",
                            "-DSR_GAME_DLL", "-DSR_NO_TRACE",
                            "-include", incWinCompat,
                            incRt,
                            incPlatform,
                            incGame,
                            incGen,
                            src.getAbsolutePath(),
                            "-o", tmpObj.getAbsolutePath()
                    );

                    long startNs = System.nanoTime();
                    ProcessOutput po = runZigProcess(cmd, workDir, zigLib, zigCache, zigTmp, cancel, tracker);
                    long durMs = (System.nanoTime() - startNs) / 1000000L;

                    if (cancel != null && cancel.isCancelled()) {
                        tmpObj.delete();
                        synchronized (s.lock) {
                            s.running--;
                            s.lock.notifyAll();
                        }
                        break;
                    }

                    if (po.exitCode == 0 && tmpObj.isFile() && tmpObj.length() > 0 && tmpObj.renameTo(obj)) {
                        synchronized (s.lock) {
                            s.running--;
                            s.doneCount++;
                            s.okCount++;
                            s.sumDurMs += durMs;
                            s.lock.notifyAll();
                            doneNow = s.doneCount;
                            runningNow = s.running;
                            etaNow = s.etaMs();
                        }
                        if (progress != null) {
                            progress.onChunk(doneNow, totalCount, runningNow, etaNow);
                        }
                        continue;
                    }

                    tmpObj.delete();
                    // Killed by the system (signal): exit code is 128 + signal number.
                    boolean signalKill = po.exitCode > 128 && po.exitCode <= 192;
                    boolean requeued = false;
                    boolean firstFailure = false;
                    String msg = L("Erro ao compilar " + src.getName() + " (codigo " + po.exitCode + ").",
                                   "Failed to compile " + src.getName() + " (exit " + po.exitCode + ").");
                    synchronized (s.lock) {
                        s.running--;
                        if (!s.failed && signalKill && s.attempts[idx] == 0) {
                            s.attempts[idx]++;
                            s.queue.addLast(idx);
                            s.halveTarget();
                            requeued = true;
                        } else if (!s.failed) {
                            s.failed = true;
                            s.firstError = new InstallException(msg, po.tailOutput, true);
                            firstFailure = true;
                        }
                        s.lock.notifyAll();
                    }
                    if (firstFailure) {
                        tracker.killAll();
                    }
                    if (!requeued) break;
                }
            }, "t3b-cc-" + w);
            workers.add(t);
            t.start();
        }

        for (int i = 0; i < workers.size(); i++) {
            try {
                workers.get(i).join();
            } catch (InterruptedException e) {
                tracker.killAll();
                Thread.currentThread().interrupt();
                throw new CancelledException();
            }
        }

        if (cancel != null && cancel.isCancelled()) {
            throw new CancelledException();
        }
        InstallException err = s.firstError;
        if (err != null) {
            throw err;
        }
        return allObjs;
    }

    /**
     * Shared state of one compileAll run. Fields are guarded by {@code lock}.
     * Decides when a new zig process may start: free RAM, the current job target,
     * and Android's low-memory signals (which halve the target).
     */
    private static final class CompileSched {
        final Object lock = new Object();
        final int total;
        final ArrayDeque<Integer> queue = new ArrayDeque<>();
        final int[] attempts;
        int doneCount;
        int running;
        int target = 1;
        int okCount;
        long sumDurMs;
        long startsCount;
        long startsRunningSum;
        boolean failed;
        InstallException firstError;
        private int seenPressure;
        private boolean lowSeen;
        private long lastAvail = Long.MAX_VALUE;

        CompileSched(int total, int alreadyDone, int pending) {
            this.total = total;
            this.doneCount = alreadyDone;
            this.attempts = new int[pending];
            for (int i = 0; i < pending; i++) queue.addLast(i);
            this.seenPressure = sMemPressure.get();
        }

        void halveTarget() {
            target = Math.max(1, target / 2);
        }

        /** Next index to compile, or -1 when nothing more should run. Call with lock held. */
        int waitForSlot(ActivityManager am, CancelSignal cancel) {
            while (true) {
                if (failed || queue.isEmpty() || (cancel != null && cancel.isCancelled())) return -1;
                applyMemoryPolicy(am);
                // Always allow one job; more only while there is free RAM.
                if (running == 0 || (running < target && lastAvail >= START_MIN_AVAIL)) {
                    int idx = queue.pollFirst();
                    running++;
                    startsCount++;
                    startsRunningSum += running;
                    return idx;
                }
                try {
                    lock.wait(500L);
                } catch (InterruptedException e) {
                    Thread.currentThread().interrupt();
                    return -1;
                }
            }
        }

        private void applyMemoryPolicy(ActivityManager am) {
            if (am == null) {
                lastAvail = Long.MAX_VALUE;
                return;
            }
            int pressure = sMemPressure.get();
            if (pressure != seenPressure) {
                seenPressure = pressure;
                halveTarget();
            }
            ActivityManager.MemoryInfo mi = new ActivityManager.MemoryInfo();
            am.getMemoryInfo(mi);
            if (mi.lowMemory && !lowSeen) {
                halveTarget();
            }
            lowSeen = mi.lowMemory;
            lastAvail = mi.availMem;
        }

        /** Estimated ms left, or -1 until 5 chunks have finished in this session. Call with lock held. */
        long etaMs() {
            if (okCount < 5) return -1L;
            double avgMs = sumDurMs / (double) okCount;
            double avgJobs = startsCount > 0 ? startsRunningSum / (double) startsCount : 1.0;
            long remaining = Math.max(0, total - doneCount);
            return (long) (remaining * avgMs / Math.max(1.0, avgJobs));
        }
    }

    // ---------------------------------------------------------------- step 6: link & finalize

    public static void linkAndFinalize(
            Context ctx,
            List<File> objFiles,
            File workDir,
            File gameDir,
            String okMarker,
            CancelSignal cancel,
            ProcessTracker tracker) throws InstallException, CancelledException {
        if (cancel != null && cancel.isCancelled()) throw new CancelledException();

        File zigExe = zigExecutable(ctx);
        if (!zigExe.isFile() || !zigExe.canExecute()) {
            throw new InstallException(
                    L("Compilador ausente (libzig.so nao encontrado; este APK nao e do modo -Publish).",
                      "Compiler missing (libzig.so not found; this is not a -Publish APK)."),
                    null, false);
        }

        File objsDir = new File(workDir, "objs");
        File zigLib = zigLibDir(ctx);
        File zigCache = zigCacheDir(ctx);
        File zigTmp = zigTmpDir(ctx);
        zigCache.mkdirs();
        zigTmp.mkdirs();
        gameDir.mkdirs();

        File tmpSo = new File(gameDir, "libgame.so.tmp");
        if (tmpSo.exists()) tmpSo.delete();

        List<String> cmd = new ArrayList<>(16 + objFiles.size());
        cmd.add(zigExe.getAbsolutePath());
        cmd.add("cc");
        cmd.add("-target");
        cmd.add("aarch64-linux-musl");
        cmd.add("-shared");
        cmd.add("-nostdlib");
        cmd.add("-s");
        cmd.add("-Wl,-z,max-page-size=16384");
        cmd.add("-Wl,--allow-shlib-undefined");
        for (int i = 0; i < objFiles.size(); i++) {
            cmd.add(objFiles.get(i).getName());
        }
        cmd.add("-o");
        cmd.add(tmpSo.getAbsolutePath());

        ProcessOutput po = runZigProcess(cmd, objsDir, zigLib, zigCache, zigTmp, cancel, tracker);
        if (cancel != null && cancel.isCancelled()) {
            tmpSo.delete();
            throw new CancelledException();
        }
        if (po.exitCode != 0 || !tmpSo.isFile() || tmpSo.length() == 0) {
            tmpSo.delete();
            throw new InstallException(
                    L("Erro ao linkar libgame.so (codigo " + po.exitCode + ").",
                      "Failed to link libgame.so (exit " + po.exitCode + ")."),
                    po.tailOutput, true);
        }

        File finalSo = new File(gameDir, "libgame.so");
        File workImg = new File(workDir, "image.bin");
        File workEntry = new File(workDir, "launch_entry.txt");
        File finalImg = new File(gameDir, "image.bin");
        File finalEntry = new File(gameDir, "launch_entry.txt");
        File okFile = new File(gameDir, "ok.txt");
        okFile.delete();

        try {
            Files.move(tmpSo.toPath(), finalSo.toPath(), StandardCopyOption.REPLACE_EXISTING);
            Files.move(workImg.toPath(), finalImg.toPath(), StandardCopyOption.REPLACE_EXISTING);
            Files.move(workEntry.toPath(), finalEntry.toPath(), StandardCopyOption.REPLACE_EXISTING);
        } catch (IOException e) {
            throw new InstallException(
                    L("Erro ao mover arquivos finais do jogo.", "Failed to move final game files."),
                    e.getMessage(), true);
        }

        deleteRecursive(workDir);
        deleteRecursive(zigTmp);
        writeTextFile(okFile, okMarker);
    }

    // ---------------------------------------------------------------- process & file utils

    private static final class ProcessOutput {
        final int exitCode;
        final String tailOutput;

        ProcessOutput(int exitCode, String tailOutput) {
            this.exitCode = exitCode;
            this.tailOutput = tailOutput;
        }
    }

    private static ProcessOutput runZigProcess(
            List<String> cmd,
            File cwd,
            File zigLibDir,
            File zigCacheDir,
            File zigTmpDir,
            CancelSignal cancel,
            ProcessTracker tracker) {
        ProcessBuilder pb = new ProcessBuilder(cmd);
        pb.directory(cwd);
        pb.redirectErrorStream(true);
        Map<String, String> env = pb.environment();
        env.put("ZIG_LIB_DIR", zigLibDir.getAbsolutePath());
        env.put("ZIG_GLOBAL_CACHE_DIR", zigCacheDir.getAbsolutePath());
        env.put("ZIG_LOCAL_CACHE_DIR", zigCacheDir.getAbsolutePath());
        env.put("TMPDIR", zigTmpDir.getAbsolutePath());

        final int maxLines = 35;
        Deque<String> tail = new ArrayDeque<>(maxLines);
        Process p = null;
        try {
            p = pb.start();
            tracker.add(p);
            try (BufferedReader br = new BufferedReader(new InputStreamReader(p.getInputStream(), StandardCharsets.UTF_8))) {
                String line;
                while ((line = br.readLine()) != null) {
                    if (tail.size() >= maxLines) tail.removeFirst();
                    tail.addLast(line);
                    if (cancel != null && cancel.isCancelled()) {
                        p.destroyForcibly();
                        break;
                    }
                }
            }
            int rc = p.waitFor();
            return new ProcessOutput(rc, joinLines(tail));
        } catch (InterruptedException e) {
            if (p != null) p.destroyForcibly();
            Thread.currentThread().interrupt();
            return new ProcessOutput(-1, joinLines(tail));
        } catch (IOException e) {
            if (tail.isEmpty() && e.getMessage() != null) tail.addLast(e.getMessage());
            return new ProcessOutput(-1, joinLines(tail));
        } finally {
            if (p != null) tracker.remove(p);
        }
    }

    private static String joinLines(Deque<String> lines) {
        if (lines.isEmpty()) return "";
        StringBuilder sb = new StringBuilder();
        for (String l : lines) {
            if (sb.length() > 0) sb.append('\n');
            sb.append(l);
        }
        return sb.toString();
    }

    private static byte[] readAllBytes(InputStream in) throws IOException {
        ByteArrayOutputStream bos = new ByteArrayOutputStream();
        byte[] buf = new byte[4096];
        int n;
        while ((n = in.read(buf)) != -1) {
            bos.write(buf, 0, n);
        }
        return bos.toByteArray();
    }

    private static String readTextFile(File f) {
        if (f == null || !f.isFile()) return null;
        try {
            byte[] b = Files.readAllBytes(f.toPath());
            return new String(b, StandardCharsets.UTF_8);
        } catch (IOException e) {
            return null;
        }
    }

    private static void writeTextFile(File f, String text) throws InstallException {
        try {
            File parent = f.getParentFile();
            if (parent != null) parent.mkdirs();
            Files.write(f.toPath(), text.getBytes(StandardCharsets.UTF_8));
        } catch (IOException e) {
            throw new InstallException(
                    L("Erro ao gravar arquivo de estado.", "Failed to write marker file."),
                    e.getMessage(), true);
        }
    }

    public static void deleteRecursive(File f) {
        if (f == null || !f.exists()) return;
        if (f.isDirectory()) {
            File[] children = f.listFiles();
            if (children != null) {
                for (int i = 0; i < children.length; i++) {
                    deleteRecursive(children[i]);
                }
            }
        }
        f.delete();
    }
}
