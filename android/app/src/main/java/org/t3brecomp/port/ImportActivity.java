package org.t3brecomp.port;

import android.Manifest;
import android.app.Activity;
import android.content.ComponentName;
import android.content.Context;
import android.content.Intent;
import android.content.ServiceConnection;
import android.content.SharedPreferences;
import android.content.pm.PackageManager;
import android.content.res.ColorStateList;
import android.graphics.Typeface;
import android.graphics.drawable.GradientDrawable;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.os.IBinder;
import android.util.TypedValue;
import android.view.Gravity;
import android.view.View;
import android.view.ViewGroup;
import android.widget.Button;
import android.widget.LinearLayout;
import android.widget.ProgressBar;
import android.widget.ScrollView;
import android.widget.TextView;

/**
 * Launcher activity: skips straight to {@link GameActivity} when the game is already
 * built or bundled in the APK. Otherwise lets the player pick their ULUS10567 ISO and
 * tracks {@link ImportService} progress.
 */
public class ImportActivity extends Activity implements ImportService.Listener {
    private static final int REQ_PICK_ISO = 101;
    private static final int REQ_NOTIF = 102;

    private static final int C_BG = 0xFF0E1014;
    private static final int C_CARD = 0xFF15171B;
    private static final int C_LINE = 0xFF262A31;
    private static final int C_TEXT = 0xFFECEEF1;
    private static final int C_SUB = 0xFF8F96A0;
    private static final int C_ACCENT = 0xFFE8913A;
    private static final int C_ON_ACCENT = 0xFF1B1207;
    private static final int C_CTRL = 0xFF242830;
    private static final int C_DANGER = 0xFFE5534B;
    private static final int C_ERR_BG = 0xFF1E1315;

    private float mDp;
    private boolean mBound = false;
    private ImportService mService;
    private ImportService.Snapshot mLastSnap =
            new ImportService.Snapshot(ImportService.Status.IDLE, 0, "", "", null, true);

    private TextView mDescView;
    private TextView mStepView;
    private TextView mPctView;
    private ProgressBar mProgress;
    private ScrollView mErrBox;
    private TextView mErrText;
    private Button mPrimaryBtn;
    private Button mSecondaryBtn;

    private final ServiceConnection mConn = new ServiceConnection() {
        @Override
        public void onServiceConnected(ComponentName name, IBinder binder) {
            mService = ((ImportService.LocalBinder) binder).getService();
            mService.setListener(ImportActivity.this);
        }

        @Override
        public void onServiceDisconnected(ComponentName name) {
            mService = null;
        }
    };

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        if (GameInstall.canLaunchGameDirectly(this)) {
            openGame();
            return;
        }
        mDp = getResources().getDisplayMetrics().density;
        ImportService.Snapshot savedErr = ImportService.loadLastError(this);
        if (savedErr != null) mLastSnap = savedErr;
        buildUi();
        requestNotificationPermissionOnce();
        refreshUi();
    }

    @Override
    protected void onStart() {
        super.onStart();
        if (GameInstall.canLaunchGameDirectly(this)) {
            openGame();
            return;
        }
        // The app was closed in the middle of a build (process killed): pick it up again.
        if (!ImportService.sRunning && ImportService.wasActive(this)
                && GameInstall.getResumeInfo(this).hasWorkProgress()) {
            ImportService.startResume(this);
        }
        Intent i = new Intent(this, ImportService.class);
        mBound = bindService(i, mConn, Context.BIND_AUTO_CREATE);
        refreshUi();
    }

    @Override
    protected void onStop() {
        if (mService != null) {
            mService.setListener(null);
        }
        if (mBound) {
            unbindService(mConn);
            mBound = false;
        }
        mService = null;
        super.onStop();
    }

    @Override
    protected void onActivityResult(int requestCode, int resultCode, Intent data) {
        super.onActivityResult(requestCode, resultCode, data);
        if (requestCode == REQ_PICK_ISO && resultCode == RESULT_OK && data != null && data.getData() != null) {
            Uri uri = data.getData();
            try {
                getContentResolver().takePersistableUriPermission(uri, Intent.FLAG_GRANT_READ_URI_PERMISSION);
            } catch (SecurityException ignored) {}
            ImportService.startWithUri(this, uri);
        }
    }

    @Override
    public void onStateChanged(ImportService.Snapshot snapshot) {
        if (snapshot.status == ImportService.Status.IDLE) {
            ImportService.Snapshot savedErr = ImportService.loadLastError(this);
            if (savedErr != null) {
                mLastSnap = savedErr;
                refreshUi();
                return;
            }
        }
        mLastSnap = snapshot;
        refreshUi();
    }

    private void requestNotificationPermissionOnce() {
        if (Build.VERSION.SDK_INT < 33) return;
        if (checkSelfPermission(Manifest.permission.POST_NOTIFICATIONS) == PackageManager.PERMISSION_GRANTED) return;
        SharedPreferences prefs = getSharedPreferences("t3b", MODE_PRIVATE);
        if (prefs.getBoolean("asked_notif", false)) return;
        prefs.edit().putBoolean("asked_notif", true).apply();
        requestPermissions(new String[] { Manifest.permission.POST_NOTIFICATIONS }, REQ_NOTIF);
    }

    private void openGame() {
        startActivity(new Intent(this, GameActivity.class));
        finish();
    }

    private void pickIso() {
        Intent i = new Intent(Intent.ACTION_OPEN_DOCUMENT);
        i.addCategory(Intent.CATEGORY_OPENABLE);
        i.setType("*/*");
        startActivityForResult(i, REQ_PICK_ISO);
    }

    private int dp(int v) {
        return Math.round(v * mDp);
    }

    private GradientDrawable roundedBox(int fill, int strokeColor, int radiusDp) {
        GradientDrawable d = new GradientDrawable();
        d.setColor(fill);
        d.setCornerRadius(dp(radiusDp));
        if (strokeColor != 0) d.setStroke(dp(1), strokeColor);
        return d;
    }

    private void buildUi() {
        ScrollView rootScroll = new ScrollView(this);
        rootScroll.setBackgroundColor(C_BG);
        rootScroll.setFillViewport(true);

        LinearLayout outer = new LinearLayout(this);
        outer.setOrientation(LinearLayout.VERTICAL);
        outer.setGravity(Gravity.CENTER);
        outer.setPadding(dp(20), dp(24), dp(20), dp(24));
        rootScroll.addView(outer, new ViewGroup.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));

        LinearLayout card = new LinearLayout(this);
        card.setOrientation(LinearLayout.VERTICAL);
        card.setBackground(roundedBox(C_CARD, C_LINE, 12));
        card.setPadding(dp(22), dp(22), dp(22), dp(22));
        LinearLayout.LayoutParams cardLp = new LinearLayout.LayoutParams(
                dp(540), ViewGroup.LayoutParams.WRAP_CONTENT);
        // On narrow portrait screens, clamp to parent width via maxWidth behavior
        int screenW = getResources().getDisplayMetrics().widthPixels;
        int maxCardW = screenW - dp(32);
        if (cardLp.width > maxCardW) cardLp.width = ViewGroup.LayoutParams.MATCH_PARENT;
        outer.addView(card, cardLp);

        TextView title = new TextView(this);
        title.setText("The 3rd Birthday");
        title.setTextColor(C_TEXT);
        title.setTextSize(TypedValue.COMPLEX_UNIT_SP, 22);
        title.setTypeface(Typeface.DEFAULT_BOLD);
        card.addView(title);

        mDescView = new TextView(this);
        mDescView.setText(GameInstall.L(
                "Escolha o arquivo .iso do seu jogo (ULUS10567). O celular vai montar o jogo uma vez; leva uns 10 a 20 minutos. Deixe na tomada.",
                "Choose your game's .iso file (ULUS10567). Your phone will build the game once; it takes about 10 to 20 minutes. Keep it plugged in."));
        mDescView.setTextColor(C_SUB);
        mDescView.setTextSize(TypedValue.COMPLEX_UNIT_SP, 14);
        mDescView.setLineSpacing(dp(2), 1.0f);
        LinearLayout.LayoutParams descLp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        descLp.topMargin = dp(8);
        card.addView(mDescView, descLp);

        mStepView = new TextView(this);
        mStepView.setTextColor(C_TEXT);
        mStepView.setTextSize(TypedValue.COMPLEX_UNIT_SP, 15);
        mStepView.setTypeface(Typeface.DEFAULT_BOLD);
        LinearLayout.LayoutParams stepLp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        stepLp.topMargin = dp(18);
        card.addView(mStepView, stepLp);

        mProgress = new ProgressBar(this, null, android.R.attr.progressBarStyleHorizontal);
        mProgress.setMax(1000);
        mProgress.setProgressTintList(ColorStateList.valueOf(C_ACCENT));
        mProgress.setProgressBackgroundTintList(ColorStateList.valueOf(C_CTRL));
        LinearLayout.LayoutParams progLp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, dp(10));
        progLp.topMargin = dp(8);
        card.addView(mProgress, progLp);

        mPctView = new TextView(this);
        mPctView.setTextColor(C_SUB);
        mPctView.setTextSize(TypedValue.COMPLEX_UNIT_SP, 13);
        LinearLayout.LayoutParams pctLp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        pctLp.topMargin = dp(6);
        card.addView(mPctView, pctLp);

        mErrBox = new ScrollView(this);
        mErrBox.setBackground(roundedBox(C_ERR_BG, C_DANGER, 8));
        mErrBox.setPadding(dp(12), dp(10), dp(12), dp(10));
        mErrText = new TextView(this);
        mErrText.setTextColor(0xFFF3B8B4);
        mErrText.setTextSize(TypedValue.COMPLEX_UNIT_SP, 12);
        mErrText.setTypeface(Typeface.MONOSPACE);
        mErrBox.addView(mErrText, new ViewGroup.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));
        LinearLayout.LayoutParams errLp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, dp(130));
        errLp.topMargin = dp(12);
        card.addView(mErrBox, errLp);

        LinearLayout btnRow = new LinearLayout(this);
        btnRow.setOrientation(LinearLayout.HORIZONTAL);
        btnRow.setGravity(Gravity.END);
        LinearLayout.LayoutParams rowLp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        rowLp.topMargin = dp(20);
        card.addView(btnRow, rowLp);

        mSecondaryBtn = makeButton(C_CTRL, C_TEXT);
        LinearLayout.LayoutParams secLp = new LinearLayout.LayoutParams(
                0, ViewGroup.LayoutParams.WRAP_CONTENT, 1.0f);
        secLp.rightMargin = dp(8);
        btnRow.addView(mSecondaryBtn, secLp);

        mPrimaryBtn = makeButton(C_ACCENT, C_ON_ACCENT);
        LinearLayout.LayoutParams priLp = new LinearLayout.LayoutParams(
                0, ViewGroup.LayoutParams.WRAP_CONTENT, 1.0f);
        btnRow.addView(mPrimaryBtn, priLp);

        setContentView(rootScroll);
    }

    private Button makeButton(int bg, int fg) {
        Button b = new Button(this);
        b.setAllCaps(false);
        b.setTextColor(fg);
        b.setTextSize(TypedValue.COMPLEX_UNIT_SP, 15);
        b.setTypeface(Typeface.DEFAULT_BOLD);
        b.setBackground(roundedBox(bg, 0, 8));
        b.setPadding(dp(14), dp(12), dp(14), dp(12));
        return b;
    }

    private void refreshUi() {
        if (mPrimaryBtn == null) return;

        if (!GameInstall.hasZigCompiler(this)) {
            mStepView.setVisibility(View.VISIBLE);
            mStepView.setTextColor(C_DANGER);
            mStepView.setText(GameInstall.L(
                    "APK invalido: libzig.so ausente (nao e um build -Publish).",
                    "Invalid APK: libzig.so missing (not a -Publish build)."));
            mProgress.setVisibility(View.GONE);
            mPctView.setVisibility(View.GONE);
            mErrBox.setVisibility(View.GONE);
            mPrimaryBtn.setVisibility(View.GONE);
            mSecondaryBtn.setVisibility(View.GONE);
            return;
        }

        ImportService.Snapshot s = mLastSnap;
        mStepView.setTextColor(C_TEXT);

        if (s.status == ImportService.Status.RUNNING) {
            mStepView.setVisibility(View.VISIBLE);
            mStepView.setText(s.stepTitle);
            mProgress.setVisibility(View.VISIBLE);
            mProgress.setProgress(s.progress);
            mPctView.setVisibility(View.VISIBLE);
            int pct = Math.max(0, Math.min(100, s.progress / 10));
            String det = (s.detail != null && !s.detail.isEmpty())
                    ? (pct + "% — " + s.detail) : (pct + "%");
            mPctView.setText(det);
            mErrBox.setVisibility(View.GONE);

            mPrimaryBtn.setVisibility(View.GONE);
            mSecondaryBtn.setVisibility(View.VISIBLE);
            mSecondaryBtn.setBackground(roundedBox(C_DANGER, 0, 8));
            mSecondaryBtn.setTextColor(0xFFFFFFFF);
            mSecondaryBtn.setText(GameInstall.L("Cancelar", "Cancel"));
            mSecondaryBtn.setOnClickListener(v -> ImportService.requestCancel(this));
            return;
        }

        if (s.status == ImportService.Status.DONE || GameInstall.isGameInstalled(this)) {
            mStepView.setVisibility(View.VISIBLE);
            mStepView.setTextColor(C_ACCENT);
            mStepView.setText(GameInstall.L("Pronto! O jogo foi montado.", "Ready! The game is built."));
            mProgress.setVisibility(View.VISIBLE);
            mProgress.setProgress(1000);
            mPctView.setVisibility(View.GONE);
            mErrBox.setVisibility(View.GONE);

            mSecondaryBtn.setVisibility(View.GONE);
            mPrimaryBtn.setVisibility(View.VISIBLE);
            mPrimaryBtn.setText(GameInstall.L("Jogar", "Play"));
            mPrimaryBtn.setOnClickListener(v -> openGame());
            return;
        }

        if (s.status == ImportService.Status.ERROR) {
            mStepView.setVisibility(View.VISIBLE);
            mStepView.setTextColor(C_DANGER);
            mStepView.setText(s.stepTitle);
            mProgress.setVisibility(View.VISIBLE);
            mProgress.setProgress(s.progress);
            mPctView.setVisibility(View.GONE);

            if (s.errorDetail != null && !s.errorDetail.trim().isEmpty()) {
                mErrBox.setVisibility(View.VISIBLE);
                mErrText.setText(s.errorDetail.trim());
            } else {
                mErrBox.setVisibility(View.GONE);
            }

            GameInstall.ResumeInfo info = GameInstall.getResumeInfo(this);
            if (s.retryable && info.hasIso) {
                mSecondaryBtn.setVisibility(View.VISIBLE);
                mSecondaryBtn.setBackground(roundedBox(C_CTRL, 0, 8));
                mSecondaryBtn.setTextColor(C_TEXT);
                mSecondaryBtn.setText(GameInstall.L("Escolher outra ISO", "Choose another ISO"));
                mSecondaryBtn.setOnClickListener(v -> pickIso());

                mPrimaryBtn.setVisibility(View.VISIBLE);
                mPrimaryBtn.setText(GameInstall.L("Tentar de novo", "Retry"));
                mPrimaryBtn.setOnClickListener(v -> ImportService.startResume(this));
            } else {
                mSecondaryBtn.setVisibility(View.GONE);
                mPrimaryBtn.setVisibility(View.VISIBLE);
                mPrimaryBtn.setText(GameInstall.L("Escolher ISO", "Choose ISO"));
                mPrimaryBtn.setOnClickListener(v -> pickIso());
            }
            return;
        }

        // IDLE or CANCELLED
        mErrBox.setVisibility(View.GONE);
        GameInstall.ResumeInfo info = GameInstall.getResumeInfo(this);
        if (s.status == ImportService.Status.CANCELLED || info.hasWorkProgress()) {
            mStepView.setVisibility(View.VISIBLE);
            if (info.totalExpectedObjs > 0) {
                mStepView.setText(GameInstall.L(
                        "Montagem pausada (" + info.compiledObjs + " / " + info.totalExpectedObjs + " compilados)",
                        "Build paused (" + info.compiledObjs + " / " + info.totalExpectedObjs + " compiled)"));
                mProgress.setVisibility(View.VISIBLE);
                mProgress.setProgress(280 + (info.compiledObjs * 670) / info.totalExpectedObjs);
            } else {
                mStepView.setText(s.status == ImportService.Status.CANCELLED
                        ? s.stepTitle
                        : GameInstall.L("Montagem anterior encontrada.", "Previous build found."));
                mProgress.setVisibility(View.GONE);
            }
            mPctView.setVisibility(View.GONE);

            mSecondaryBtn.setVisibility(View.VISIBLE);
            mSecondaryBtn.setBackground(roundedBox(C_CTRL, 0, 8));
            mSecondaryBtn.setTextColor(C_TEXT);
            mSecondaryBtn.setText(GameInstall.L("Escolher outra ISO", "Choose another ISO"));
            mSecondaryBtn.setOnClickListener(v -> pickIso());

            mPrimaryBtn.setVisibility(View.VISIBLE);
            mPrimaryBtn.setText(GameInstall.L("Continuar", "Resume"));
            mPrimaryBtn.setOnClickListener(v -> ImportService.startResume(this));
        } else if (info.hasIso) {
            // the disc was imported before but the built game is from an older app version:
            // rebuild from the copy the app kept, no need to pick the file again
            mStepView.setVisibility(View.VISIBLE);
            mStepView.setText(GameInstall.L(
                    "O app foi atualizado e o jogo precisa ser montado de novo (usa a ISO que voce ja importou).",
                    "The app was updated and the game needs to be built again (uses the ISO you already imported)."));
            mProgress.setVisibility(View.GONE);
            mPctView.setVisibility(View.GONE);

            mSecondaryBtn.setVisibility(View.VISIBLE);
            mSecondaryBtn.setBackground(roundedBox(C_CTRL, 0, 8));
            mSecondaryBtn.setTextColor(C_TEXT);
            mSecondaryBtn.setText(GameInstall.L("Escolher outra ISO", "Choose another ISO"));
            mSecondaryBtn.setOnClickListener(v -> pickIso());

            mPrimaryBtn.setVisibility(View.VISIBLE);
            mPrimaryBtn.setText(GameInstall.L("Atualizar o jogo", "Update the game"));
            mPrimaryBtn.setOnClickListener(v -> ImportService.startResume(this));
        } else {
            mStepView.setVisibility(View.GONE);
            mProgress.setVisibility(View.GONE);
            mPctView.setVisibility(View.GONE);
            mSecondaryBtn.setVisibility(View.GONE);

            mPrimaryBtn.setVisibility(View.VISIBLE);
            mPrimaryBtn.setText(GameInstall.L("Escolher ISO", "Choose ISO"));
            mPrimaryBtn.setOnClickListener(v -> pickIso());
        }
    }
}
