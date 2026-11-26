package org.t3brecomp.port;

import android.app.Activity;
import android.app.AlertDialog;
import android.content.Context;
import android.os.Build;
import android.os.Looper;
import android.text.InputFilter;
import android.view.KeyEvent;
import android.view.View;
import android.view.Window;
import android.view.WindowInsets;
import android.view.WindowInsetsController;
import android.view.WindowManager;
import android.view.inputmethod.EditorInfo;
import android.view.inputmethod.InputMethodManager;
import android.widget.EditText;
import android.widget.FrameLayout;
import android.window.OnBackInvokedDispatcher;

import org.libsdl.app.SDL;
import org.libsdl.app.SDLActivity;

import java.util.Locale;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.atomic.AtomicBoolean;
import java.util.concurrent.atomic.AtomicReference;
import java.util.function.Consumer;

/** Native text-entry dialog for sceUtilityOsk on Android (called from osk_android.c / settings_android.c). */
public class OskDialog {
    private static String L(String pt, String en) {
        return "pt".equals(Locale.getDefault().getLanguage()) ? pt : en;
    }

    private static void restoreImmersive(Activity act) {
        Window w = act.getWindow();
        if (w == null) return;
        if (Build.VERSION.SDK_INT >= 30) {
            WindowInsetsController ic = w.getInsetsController();
            if (ic != null) {
                ic.hide(WindowInsets.Type.systemBars());
                ic.setSystemBarsBehavior(WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE);
            }
        } else {
            SDLActivity.setWindowStyle(true);
        }
        View decor = w.getDecorView();
        if (decor != null) decor.requestFocus();
    }

    /**
     * Show a modal single-line text input dialog on the UI thread and block the calling thread
     * until the user confirms (returns the entered string) or cancels (returns null).
     */
    public static String oskInputStatic(String title, String initial, int maxLen) {
        Activity act = SDL.getContext();
        if (act == null || act.isFinishing() || act.isDestroyed()) return null;
        if (Looper.myLooper() == Looper.getMainLooper()) return null;

        final CountDownLatch latch = new CountDownLatch(1);
        final AtomicReference<String> result = new AtomicReference<>(null);

        act.runOnUiThread(() -> {
            if (act.isFinishing() || act.isDestroyed()) {
                latch.countDown();
                return;
            }

            final EditText edit = new EditText(act);
            edit.setSingleLine(true);
            edit.setImeOptions(EditorInfo.IME_ACTION_DONE | EditorInfo.IME_FLAG_NO_EXTRACT_UI);
            if (maxLen >= 0) {
                edit.setFilters(new InputFilter[] { new InputFilter.LengthFilter(maxLen) });
            }
            if (initial != null) {
                edit.setText(initial);
            }
            edit.selectAll();

            float dp = act.getResources().getDisplayMetrics().density;
            int padH = Math.round(20 * dp);
            int padV = Math.round(8 * dp);
            FrameLayout box = new FrameLayout(act);
            box.setPadding(padH, padV, padH, 0);
            box.addView(edit, new FrameLayout.LayoutParams(
                    FrameLayout.LayoutParams.MATCH_PARENT,
                    FrameLayout.LayoutParams.WRAP_CONTENT));

            String dlgTitle = (title == null || title.trim().isEmpty())
                    ? L("Digite o texto", "Enter text") : title;

            final AtomicBoolean done = new AtomicBoolean(false);
            final AlertDialog[] holder = new AlertDialog[1];
            final Consumer<String> finish = value -> {
                if (!done.compareAndSet(false, true)) return;
                result.set(value);
                InputMethodManager imm = (InputMethodManager) act.getSystemService(Context.INPUT_METHOD_SERVICE);
                if (imm != null) imm.hideSoftInputFromWindow(edit.getWindowToken(), 0);
                AlertDialog d = holder[0];
                if (d != null && d.isShowing()) d.dismiss();
                restoreImmersive(act);
                latch.countDown();
            };

            AlertDialog dlg = new AlertDialog.Builder(act, android.R.style.Theme_DeviceDefault_Dialog_Alert)
                    .setTitle(dlgTitle)
                    .setView(box)
                    .setCancelable(false)
                    .setPositiveButton("OK", (d, which) -> finish.accept(edit.getText().toString()))
                    .setNegativeButton(L("Cancelar", "Cancel"), (d, which) -> finish.accept(null))
                    .create();
            holder[0] = dlg;
            dlg.setCanceledOnTouchOutside(false);

            dlg.setOnKeyListener((d, keyCode, event) -> {
                if (keyCode == KeyEvent.KEYCODE_BACK) {
                    if (event.getAction() == KeyEvent.ACTION_UP) {
                        finish.accept(null);
                    }
                    return true;
                }
                return false;
            });

            if (Build.VERSION.SDK_INT >= 33) {
                dlg.getOnBackInvokedDispatcher().registerOnBackInvokedCallback(
                        OnBackInvokedDispatcher.PRIORITY_DEFAULT,
                        () -> finish.accept(null));
            }

            dlg.setOnDismissListener(d -> {
                restoreImmersive(act);
                if (done.compareAndSet(false, true)) {
                    result.set(null);
                    latch.countDown();
                }
            });

            edit.setOnEditorActionListener((v, actionId, event) -> {
                if (actionId == EditorInfo.IME_ACTION_DONE
                        || actionId == EditorInfo.IME_ACTION_GO
                        || actionId == EditorInfo.IME_ACTION_SEND
                        || (event != null && event.getAction() == KeyEvent.ACTION_DOWN
                            && (event.getKeyCode() == KeyEvent.KEYCODE_ENTER
                                || event.getKeyCode() == KeyEvent.KEYCODE_NUMPAD_ENTER))) {
                    finish.accept(edit.getText().toString());
                    return true;
                }
                return false;
            });

            Window dw = dlg.getWindow();
            if (dw != null) {
                dw.setSoftInputMode(WindowManager.LayoutParams.SOFT_INPUT_STATE_ALWAYS_VISIBLE);
            }
            dlg.show();
            edit.requestFocus();
            edit.selectAll();
        });

        try {
            latch.await();
        } catch (InterruptedException e) {
            Thread.currentThread().interrupt();
            return null;
        }
        return result.get();
    }
}
