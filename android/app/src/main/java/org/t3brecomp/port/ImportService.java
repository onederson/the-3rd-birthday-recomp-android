package org.t3brecomp.port;

import android.app.Notification;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.app.PendingIntent;
import android.app.Service;
import android.content.ComponentCallbacks2;
import android.content.Context;
import android.content.Intent;
import android.content.pm.ServiceInfo;
import android.net.Uri;
import android.os.Binder;
import android.os.Build;
import android.os.Handler;
import android.os.IBinder;
import android.os.Looper;
import android.os.PowerManager;

import java.io.File;
import java.util.List;
import java.util.concurrent.atomic.AtomicBoolean;

/**
 * Foreground service (dataSync) that copies the ISO, runs the Java recompiler,
 * and invokes zig cc to build libgame.so on the device. Survives activity exit
 * and supports clean cancellation + resumption.
 */
public class ImportService extends Service {
    public static final String ACTION_START = "org.t3brecomp.port.action.IMPORT_START";
    public static final String ACTION_CANCEL = "org.t3brecomp.port.action.IMPORT_CANCEL";

    private static final String CHANNEL_ID = "t3b_import";
    private static final int NOTIF_PROGRESS_ID = 1001;
    private static final int NOTIF_DONE_ID = 1002;
    private static final long WAKELOCK_TIMEOUT_MS = 2L * 60L * 60L * 1000L;
    private static final String PREFS_SERVICE = "t3b_service";
    private static final String KEY_ACTIVE = "active";

    /** True while a build is running in this process. */
    public static volatile boolean sRunning = false;

    /** True when a build was started and has not ended (done, cancelled or error). Survives process death. */
    public static boolean wasActive(Context ctx) {
        return ctx.getSharedPreferences(PREFS_SERVICE, MODE_PRIVATE).getBoolean(KEY_ACTIVE, false);
    }

    private static void setActive(Context ctx, boolean active) {
        ctx.getSharedPreferences(PREFS_SERVICE, MODE_PRIVATE).edit().putBoolean(KEY_ACTIVE, active).apply();
    }

    public enum Status {
        IDLE,
        RUNNING,
        DONE,
        CANCELLED,
        ERROR
    }

    public static final class Snapshot {
        public final Status status;
        public final int progress;       // 0 .. 1000
        public final String stepTitle;
        public final String detail;
        public final String errorDetail;
        public final boolean retryable;

        public Snapshot(Status status, int progress, String stepTitle, String detail,
                        String errorDetail, boolean retryable) {
            this.status = status;
            this.progress = progress;
            this.stepTitle = stepTitle;
            this.detail = detail;
            this.errorDetail = errorDetail;
            this.retryable = retryable;
        }
    }

    public interface Listener {
        void onStateChanged(Snapshot snapshot);
    }

    public final class LocalBinder extends Binder {
        public ImportService getService() {
            return ImportService.this;
        }
    }

    private final IBinder mBinder = new LocalBinder();
    private final Handler mMain = new Handler(Looper.getMainLooper());
    private final AtomicBoolean mCancelled = new AtomicBoolean(false);
    private final GameInstall.ProcessTracker mProcesses = new GameInstall.ProcessTracker();

    private NotificationManager mNotifMgr;
    private Listener mListener;
    private Thread mWorker;
    private volatile Snapshot mState = new Snapshot(Status.IDLE, 0, "", "", null, true);
    private long mLastNotifMs = 0L;

    public static void startWithUri(Context ctx, Uri isoUri) {
        Intent i = new Intent(ctx, ImportService.class);
        i.setAction(ACTION_START);
        if (isoUri != null) {
            i.setData(isoUri);
            i.addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION);
        }
        ctx.startForegroundService(i);
    }

    public static void startResume(Context ctx) {
        startWithUri(ctx, null);
    }

    public static void requestCancel(Context ctx) {
        Intent i = new Intent(ctx, ImportService.class);
        i.setAction(ACTION_CANCEL);
        ctx.startService(i);
    }

    @Override
    public void onCreate() {
        super.onCreate();
        mNotifMgr = (NotificationManager) getSystemService(NOTIFICATION_SERVICE);
        ensureChannel();
    }

    @Override
    public IBinder onBind(Intent intent) {
        return mBinder;
    }

    @Override
    public int onStartCommand(Intent intent, int flags, int startId) {
        String action = intent != null ? intent.getAction() : null;
        if (ACTION_CANCEL.equals(action)) {
            cancelWork();
            return START_NOT_STICKY;
        }
        if (ACTION_START.equals(action) || intent == null) {
            Uri uri = intent != null ? intent.getData() : null;
            if (mWorker == null || !mWorker.isAlive()) {
                // Restarted by Android after the process was killed: resume only if a build was in progress.
                if (intent == null && !wasActive(this)) {
                    stopSelf();
                    return START_NOT_STICKY;
                }
                startWork(uri);
            }
        }
        // START_STICKY: if Android kills the process mid-build, it recreates the service (null intent)
        // and the build continues from the files already on disk.
        return START_STICKY;
    }

    @Override
    public void onTrimMemory(int level) {
        if (level >= ComponentCallbacks2.TRIM_MEMORY_RUNNING_LOW) {
            GameInstall.sMemPressure.incrementAndGet();
        }
    }

    @Override
    public void onDestroy() {
        cancelWork();
        super.onDestroy();
    }

    public Snapshot getSnapshot() {
        return mState;
    }

    public void setListener(Listener listener) {
        mListener = listener;
        if (listener != null) {
            final Snapshot snap = mState;
            mMain.post(() -> {
                if (mListener == listener) listener.onStateChanged(snap);
            });
        }
    }

    private void ensureChannel() {
        if (mNotifMgr == null) return;
        NotificationChannel ch = new NotificationChannel(
                CHANNEL_ID,
                GameInstall.L("Instalacao do jogo", "Game setup"),
                NotificationManager.IMPORTANCE_LOW);
        ch.setShowBadge(false);
        mNotifMgr.createNotificationChannel(ch);
    }

    private void startForegroundCompat(Notification notif) {
        if (Build.VERSION.SDK_INT >= 29) {
            startForeground(NOTIF_PROGRESS_ID, notif, ServiceInfo.FOREGROUND_SERVICE_TYPE_DATA_SYNC);
        } else {
            startForeground(NOTIF_PROGRESS_ID, notif);
        }
    }

    private Notification buildProgressNotification(String title, String detail, int progress) {
        Intent openIntent = new Intent(this, ImportActivity.class);
        openIntent.addFlags(Intent.FLAG_ACTIVITY_SINGLE_TOP | Intent.FLAG_ACTIVITY_CLEAR_TOP);
        PendingIntent contentPi = PendingIntent.getActivity(
                this, 0, openIntent, PendingIntent.FLAG_UPDATE_CURRENT | PendingIntent.FLAG_IMMUTABLE);

        Intent cancelIntent = new Intent(this, ImportService.class);
        cancelIntent.setAction(ACTION_CANCEL);
        PendingIntent cancelPi = PendingIntent.getService(
                this, 1, cancelIntent, PendingIntent.FLAG_UPDATE_CURRENT | PendingIntent.FLAG_IMMUTABLE);

        Notification.Action cancelAction = new Notification.Action.Builder(
                null,
                GameInstall.L("Cancelar", "Cancel"),
                cancelPi).build();

        String text = (detail != null && !detail.isEmpty()) ? (title + " — " + detail) : title;
        Notification.Builder nb = new Notification.Builder(this, CHANNEL_ID)
                .setSmallIcon(android.R.drawable.stat_sys_download)
                .setContentTitle("The 3rd Birthday")
                .setContentText(text)
                .setContentIntent(contentPi)
                .setOngoing(true)
                .setOnlyAlertOnce(true)
                .setProgress(1000, Math.max(0, Math.min(1000, progress)), false)
                .addAction(cancelAction);
        return nb.build();
    }

    private void postDoneNotification() {
        if (mNotifMgr == null || mListener != null) return;
        Intent openIntent = new Intent(this, GameActivity.class);
        openIntent.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
        PendingIntent contentPi = PendingIntent.getActivity(
                this, 2, openIntent, PendingIntent.FLAG_UPDATE_CURRENT | PendingIntent.FLAG_IMMUTABLE);
        Notification n = new Notification.Builder(this, CHANNEL_ID)
                .setSmallIcon(android.R.drawable.stat_sys_download_done)
                .setContentTitle("The 3rd Birthday")
                .setContentText(GameInstall.L("Jogo pronto! Toque para jogar", "Game ready! Tap to play"))
                .setContentIntent(contentPi)
                .setAutoCancel(true)
                .build();
        mNotifMgr.notify(NOTIF_DONE_ID, n);
    }

    private void updateProgress(int progress, String title, String detail, boolean forceNotif) {
        Snapshot snap = new Snapshot(Status.RUNNING, progress, title, detail, null, true);
        mState = snap;
        long now = android.os.SystemClock.uptimeMillis();
        if (forceNotif || now - mLastNotifMs >= 400L) {
            mLastNotifMs = now;
            if (mNotifMgr != null) {
                mNotifMgr.notify(NOTIF_PROGRESS_ID, buildProgressNotification(title, detail, progress));
            }
        }
        notifyListener(snap);
    }

    private void finishState(Snapshot snap) {
        mState = snap;
        sRunning = false;
        setActive(this, false);
        saveLastError(this, snap);
        stopForeground(STOP_FOREGROUND_REMOVE);
        notifyListener(snap);
        if (snap.status == Status.DONE) {
            postDoneNotification();
        }
        stopSelf();
    }

    public static void saveLastError(Context ctx, Snapshot snap) {
        android.content.SharedPreferences sp = ctx.getSharedPreferences("t3b_import", MODE_PRIVATE);
        if (snap != null && snap.status == Status.ERROR) {
            sp.edit()
                    .putBoolean("has_err", true)
                    .putInt("err_prog", snap.progress)
                    .putString("err_title", snap.stepTitle)
                    .putString("err_detail", snap.errorDetail)
                    .putBoolean("err_retry", snap.retryable)
                    .apply();
        } else {
            sp.edit().clear().apply();
        }
    }

    public static Snapshot loadLastError(Context ctx) {
        android.content.SharedPreferences sp = ctx.getSharedPreferences("t3b_import", MODE_PRIVATE);
        if (!sp.getBoolean("has_err", false)) return null;
        return new Snapshot(
                Status.ERROR,
                sp.getInt("err_prog", 0),
                sp.getString("err_title", ""),
                "",
                sp.getString("err_detail", null),
                sp.getBoolean("err_retry", true));
    }

    private void notifyListener(Snapshot snap) {
        final Listener l = mListener;
        if (l != null) {
            mMain.post(() -> {
                if (mListener == l) l.onStateChanged(snap);
            });
        }
    }

    public void cancelWork() {
        mCancelled.set(true);
        mProcesses.killAll();
        Thread w = mWorker;
        if (w != null && w.isAlive()) {
            w.interrupt();
        } else if (mState.status == Status.RUNNING) {
            finishState(new Snapshot(
                    Status.CANCELLED,
                    mState.progress,
                    GameInstall.L("Cancelado. O progresso compilado foi mantido.",
                                  "Cancelled. Compiled progress was kept."),
                    "", null, true));
        }
    }

    private void startWork(final Uri uri) {
        mCancelled.set(false);
        saveLastError(this, null);
        if (mNotifMgr != null) mNotifMgr.cancel(NOTIF_DONE_ID);

        String initTitle = uri == null
                ? GameInstall.L("Continuando a montagem...", "Continuing the build...")
                : GameInstall.L("Preparando...", "Preparing...");
        sRunning = true;
        setActive(this, true);
        mState = new Snapshot(Status.RUNNING, 0, initTitle, "", null, true);
        startForegroundCompat(buildProgressNotification(initTitle, "", 0));
        notifyListener(mState);

        mWorker = new Thread(() -> runPipeline(uri), "t3b-import");
        mWorker.start();
    }

    private void runPipeline(Uri uri) {
        PowerManager.WakeLock wakeLock = null;
        PowerManager pm = (PowerManager) getSystemService(POWER_SERVICE);
        if (pm != null) {
            wakeLock = pm.newWakeLock(PowerManager.PARTIAL_WAKE_LOCK, "t3brecomp:ImportService");
            wakeLock.setReferenceCounted(false);
            wakeLock.acquire(WAKELOCK_TIMEOUT_MS);
        }

        final GameInstall.CancelSignal cancel = () -> mCancelled.get() || Thread.currentThread().isInterrupted();

        try {
            if (!GameInstall.hasZigCompiler(this)) {
                throw new GameInstall.InstallException(
                        GameInstall.L("Este APK nao possui o compilador (libzig.so ausente — nao e um APK do modo -Publish).",
                                      "Compiler missing (libzig.so not found — this is not a -Publish APK)."),
                        null, false);
            }

            File iso;
            if (uri != null) {
                String copyTitle = GameInstall.L("Copiando ISO...", "Copying ISO...");
                updateProgress(10, copyTitle, "", true);
                final long[] lastUpdateMs = { 0L };
                iso = GameInstall.copyIsoFromUri(this, uri, cancel, (copied, total) -> {
                    long now = android.os.SystemClock.uptimeMillis();
                    if (now - lastUpdateMs[0] < 250L && (total <= 0 || copied < total)) return;
                    lastUpdateMs[0] = now;
                    int p = total > 0 ? (int) (10 + (copied * 90L) / total) : 50;
                    String det = total > 0
                            ? (GameInstall.formatSize(copied) + " / " + GameInstall.formatSize(total))
                            : GameInstall.formatSize(copied);
                    updateProgress(p, copyTitle, det, false);
                });
            } else {
                iso = GameInstall.isoFile(this);
                if (iso == null || !iso.isFile()) {
                    throw new GameInstall.InstallException(
                            GameInstall.L("Arquivo ISO nao encontrado.", "ISO file not found."),
                            null, false);
                }
                GameInstall.checkFreeSpaceForResume(this, GameInstall.getResumeInfo(this));
            }

            // Step 4c (extract kit & zig_lib before recomp so hooks.txt is available)
            String kitVer = GameInstall.readKitVersion(this);
            updateProgress(110,
                    GameInstall.L("Extraindo compilador...", "Extracting compiler..."),
                    "", true);
            GameInstall.extractAssetsIfNeeded(this, kitVer, cancel);

            // Step 4a: decrypt -> work/eboot.elf
            File workDir = GameInstall.workDir(this);
            updateProgress(140,
                    GameInstall.L("Descriptografando EBOOT...", "Decrypting EBOOT..."),
                    "", true);
            File elfFile = GameInstall.decryptEboot(iso, workDir, cancel);

            // Step 4b: Java recomp
            File kitDir = GameInstall.kitDir(this);
            File hooksFile = new File(kitDir, "game/hooks.txt");
            String recompTitle = GameInstall.L("Gerando codigo C...", "Generating C code...");
            updateProgress(160, recompTitle, "", true);
            GameInstall.runRecomp(elfFile, hooksFile, workDir, kitVer, (fraction, stage) -> {
                int p = 160 + Math.round(fraction * 120.0f); // 160..280
                updateProgress(p, recompTitle, Math.round(fraction * 100.0f) + "%", false);
            }, cancel);

            // Step 4d: compile chunks with zig cc
            String compTitle = GameInstall.L("Compilando jogo...", "Compiling game...");
            updateProgress(280, compTitle, "", true);
            final long[] lastCompMs = { 0L };
            List<File> objs = GameInstall.compileAll(this, workDir, kitDir, cancel, mProcesses,
                    (done, total, running, etaMs) -> {
                long now = android.os.SystemClock.uptimeMillis();
                boolean last = total > 0 && done >= total;
                // At most one text update per second (the last one always goes through).
                if (!last && lastCompMs[0] != 0L && now - lastCompMs[0] < 1000L) return;
                lastCompMs[0] = now;
                int pct = total > 0 ? (done * 100) / total : 100;
                int p = 280 + (total > 0 ? (done * 670) / total : 670); // 280..950
                updateProgress(p, compTitle + " " + pct + "%",
                        GameInstall.compileDetail(etaMs, running), false);
            });

            // Step 4e: link & finalize
            updateProgress(960,
                    GameInstall.L("Finalizando (linkando libgame.so)...", "Finalizing (linking libgame.so)..."),
                    "", true);
            GameInstall.linkAndFinalize(
                    this,
                    objs,
                    workDir,
                    GameInstall.gameDir(this),
                    GameInstall.expectedOkMarker(this),
                    cancel,
                    mProcesses);

            finishState(new Snapshot(
                    Status.DONE,
                    1000,
                    GameInstall.L("Pronto!", "Ready!"),
                    "", null, false));
        } catch (GameInstall.CancelledException e) {
            finishState(new Snapshot(
                    Status.CANCELLED,
                    mState.progress,
                    GameInstall.L("Cancelado. O progresso compilado foi mantido.",
                                  "Cancelled. Compiled progress was kept."),
                    "", null, true));
        } catch (GameInstall.InstallException e) {
            finishState(new Snapshot(
                    Status.ERROR,
                    mState.progress,
                    e.getMessage(),
                    "",
                    e.detail,
                    e.retryable));
        } catch (Throwable t) {
            finishState(new Snapshot(
                    Status.ERROR,
                    mState.progress,
                    GameInstall.L("Erro inesperado na instalacao.", "Unexpected setup error."),
                    "",
                    t.getClass().getSimpleName() + ": " + t.getMessage(),
                    true));
        } finally {
            mProcesses.killAll();
            if (wakeLock != null && wakeLock.isHeld()) {
                try {
                    wakeLock.release();
                } catch (Throwable ignored) {}
            }
        }
    }
}
