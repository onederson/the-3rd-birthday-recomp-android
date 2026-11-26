package org.t3brecomp.port;

import android.content.SharedPreferences;
import android.hardware.display.DisplayManager;
import android.view.Display;
import android.view.WindowManager;
import android.os.Build;
import android.os.Bundle;
import android.view.InputDevice;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.View;
import android.widget.RelativeLayout;
import android.window.OnBackInvokedCallback;
import android.window.OnBackInvokedDispatcher;

import org.libsdl.app.SDLActivity;

/** SDL3 activity: loads libSDL3.so and libmain.so (the runtime). The runtime itself dlopens
 *  libgame.so, the game code recompiled from the player's disc. */
public class GameActivity extends SDLActivity implements SettingsPanel.Host {
    private TouchControls mTouchControls;
    private TouchLayoutEditor mTouchEditor;
    private SettingsPanel mSettings;
    private SharedPreferences mPrefs;
    private boolean mControllerSeen = false;   // auto mode: a controller hid the touch controls

    @Override
    protected String[] getLibraries() {
        return new String[] { "SDL3", "main" };
    }

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        mPrefs = getSharedPreferences("t3b", MODE_PRIVATE);
        sInstance = this;

        if (mLayout != null) {
            mTouchControls = new TouchControls(this);
            mLayout.addView(mTouchControls, new RelativeLayout.LayoutParams(
                    RelativeLayout.LayoutParams.MATCH_PARENT,
                    RelativeLayout.LayoutParams.MATCH_PARENT));
            mTouchControls.loadLayoutJson(mPrefs.getString("touch_layout", null));
            applyTouchPrefs();
            // no system focus outline around the game (it appeared after using the settings
            // panel with a controller: Android draws it on the focused surface in key mode)
            for (int i = 0; i < mLayout.getChildCount(); i++)
                mLayout.getChildAt(i).setDefaultFocusHighlightEnabled(false);
        }

        // Back (button or gesture) opens the game's settings menu: the runtime gets it as a key
        // event. From Android 13 (and always when targeting 36) the system would otherwise
        // close the activity on Back without asking SDLActivity.onBackPressed. With the settings
        // panel open, Back closes it.
        if (Build.VERSION.SDK_INT >= 33) {
            OnBackInvokedCallback consume = () -> {
                // A Back key (button nav, adb) already went through dispatchKeyEvent and then
                // reaches this callback too: acting again closed the panel and reopened the menu.
                if (android.os.SystemClock.uptimeMillis() - mLastBackKeyMs < 600) return;
                if (isEditingLayout()) mTouchEditor.cancel();
                else if (mSettings != null && mSettings.isOpen()) mSettings.close();
                else if (!SDLActivity.mBrokenLibraries) {
                    // Android 13+ gesture back invokes this callback instead of KEYCODE_BACK.
                    SDLActivity.onNativeKeyDown(KeyEvent.KEYCODE_BACK);
                    SDLActivity.onNativeKeyUp(KeyEvent.KEYCODE_BACK);
                }
            };
            getOnBackInvokedDispatcher().registerOnBackInvokedCallback(
                    OnBackInvokedDispatcher.PRIORITY_DEFAULT, consume);
        }
    }

    // ---------------------------------------------------------------- settings panel

    private static GameActivity sInstance;

    /** Called by the runtime (game thread, settings_android.c) with every setting as JSON. */
    public static void showSettingsStatic(String json) {
        GameActivity a = sInstance;
        if (a == null || a.isFinishing() || a.isDestroyed()) throw new IllegalStateException("no activity");
        a.showSettings(json);
    }

    public void showSettings(final String json) {
        runOnUiThread(() -> {
            if (mLayout == null) return;
            if (mSettings == null) {
                mSettings = new SettingsPanel(this, this);
                mLayout.addView(mSettings, new RelativeLayout.LayoutParams(
                        RelativeLayout.LayoutParams.MATCH_PARENT,
                        RelativeLayout.LayoutParams.MATCH_PARENT));
            }
            if (mTouchControls != null) mTouchControls.resetTouches();
            mSettings.bringToFront();
            mSettings.open(json);
        });
    }

    @Override
    public void onSettingsClosed() {
        // keys go back to the game surface
        View surface = mLayout != null && mLayout.getChildCount() > 0 ? mLayout.getChildAt(0) : null;
        if (surface != null) surface.requestFocus();
    }

    // ---------------------------------------------------------------- display refresh rate

    /** The rate the game asked for (graphics.cfg refresh_rate: 0 = highest; 60 when in-between
     *  frames are off) picks a display mode of the same resolution; the rate actually in use is
     *  reported back to the presenter (it spaces the frames for it). */
    public static native void nativeDisplayHz(float hz);
    private int mWantHz = -1;

    public static void setRefreshStatic(int hz) {
        GameActivity a = sInstance;
        if (a != null) a.runOnUiThread(() -> a.applyRefresh(hz));
    }

    private Display display() {
        return Build.VERSION.SDK_INT >= 30 ? getDisplay() : getWindowManager().getDefaultDisplay();
    }

    private void applyRefresh(int hz) {
        mWantHz = hz;
        Display d = display();
        if (d == null) return;
        Display.Mode cur = d.getMode(), best = null;
        for (Display.Mode m : d.getSupportedModes()) {
            if (m.getPhysicalWidth() != cur.getPhysicalWidth() || m.getPhysicalHeight() != cur.getPhysicalHeight()) continue;
            float r = m.getRefreshRate();
            if (best == null) { best = m; continue; }
            float b = best.getRefreshRate();
            if (hz <= 0) { if (r > b) best = m; }
            else {
                // the lowest rate that reaches hz, else the highest there is
                boolean rOk = r >= hz - 1, bOk = b >= hz - 1;
                if (rOk && (!bOk || r < b)) best = m;
                else if (!rOk && !bOk && r > b) best = m;
            }
        }
        if (best == null) return;
        WindowManager.LayoutParams lp = getWindow().getAttributes();
        lp.preferredDisplayModeId = best.getModeId();
        getWindow().setAttributes(lp);
        mWantRate = best.getRefreshRate();
        voteSurfaceRate();
        reportHz();
    }

    private float mWantRate = 0.0f;

    /** Android 15 holds apps marked as games to 60 Hz ("game default frame rate") unless their
     *  surface asks for a rate of its own. */
    private void voteSurfaceRate() {
        if (Build.VERSION.SDK_INT < 31 || mWantRate <= 0.0f || mSurface == null) return;
        try {
            android.view.Surface sf = mSurface.getHolder().getSurface();
            if (sf != null && sf.isValid())
                sf.setFrameRate(mWantRate, android.view.Surface.FRAME_RATE_COMPATIBILITY_FIXED_SOURCE,
                                android.view.Surface.CHANGE_FRAME_RATE_ALWAYS);
        } catch (RuntimeException e) { /* surface going away */ }
    }

    private void reportHz() {
        Display d = display();
        if (d == null) return;
        try { nativeDisplayHz(d.getRefreshRate()); } catch (UnsatisfiedLinkError e) { /* not loaded yet */ }
    }

    @Override public int[] refreshRates() {
        Display d = display();
        if (d == null) return new int[]{ 60 };
        Display.Mode cur = d.getMode();
        java.util.TreeSet<Integer> set = new java.util.TreeSet<>();
        for (Display.Mode m : d.getSupportedModes())
            if (m.getPhysicalWidth() == cur.getPhysicalWidth() && m.getPhysicalHeight() == cur.getPhysicalHeight())
                set.add(Math.round(m.getRefreshRate()));
        int[] r = new int[set.size()]; int i = 0;
        for (int v : set) r[i++] = v;
        return r;
    }

    private final DisplayManager.DisplayListener mDisplayListener = new DisplayManager.DisplayListener() {
        @Override public void onDisplayAdded(int id) {}
        @Override public void onDisplayRemoved(int id) {}
        @Override public void onDisplayChanged(int id) { reportHz(); }
    };

    @Override
    protected void onResume() {
        super.onResume();
        DisplayManager dm = (DisplayManager) getSystemService(DISPLAY_SERVICE);
        if (dm != null) dm.registerDisplayListener(mDisplayListener, null);
        if (mWantHz >= 0) applyRefresh(mWantHz); else reportHz();
    }

    @Override
    protected void onPause() {
        DisplayManager dm = (DisplayManager) getSystemService(DISPLAY_SERVICE);
        if (dm != null) dm.unregisterDisplayListener(mDisplayListener);
        super.onPause();
    }

    @Override public int touchMode() { return mPrefs.getInt("touch_mode", 0); }
    @Override public float touchOpacity() { return mPrefs.getFloat("touch_opacity", 1.0f); }
    @Override public float touchSize() { return mPrefs.getFloat("touch_size", 1.0f); }
    @Override public float textScale() { return mPrefs.getFloat("text_scale", 1.25f); }
    @Override public void setTouchMode(int m) { mPrefs.edit().putInt("touch_mode", m).apply(); applyTouchPrefs(); }
    @Override public void setTouchOpacity(float a) { mPrefs.edit().putFloat("touch_opacity", a).apply(); applyTouchPrefs(); }
    @Override public void setTouchSize(float s) { mPrefs.edit().putFloat("touch_size", s).apply(); applyTouchPrefs(); }
    @Override public void setTextScale(float s) { mPrefs.edit().putFloat("text_scale", s).apply(); }

    private boolean isEditingLayout() {
        return mTouchEditor != null && mTouchEditor.getVisibility() == View.VISIBLE;
    }

    @Override
    public void editTouchLayout() {
        if (mLayout == null || mTouchControls == null) return;
        if (mSettings != null) mSettings.setVisibility(View.GONE);
        mTouchControls.setEditMode(true);
        mTouchControls.setVisibility(View.VISIBLE);
        if (mTouchEditor == null) {
            mTouchEditor = new TouchLayoutEditor(this, mTouchControls, (saved, json) -> {
                if (saved) {
                    SharedPreferences.Editor ed = mPrefs.edit();
                    if (json == null || json.isEmpty()) ed.remove("touch_layout");
                    else ed.putString("touch_layout", json);
                    ed.apply();
                }
                mTouchEditor.setVisibility(View.GONE);
                applyTouchPrefs();
                mTouchControls.setEditMode(false);
                if (mSettings != null) {
                    mSettings.setVisibility(View.VISIBLE);
                    mSettings.bringToFront();
                    mSettings.requestFocus();
                }
            });
            mLayout.addView(mTouchEditor, new RelativeLayout.LayoutParams(
                    RelativeLayout.LayoutParams.MATCH_PARENT,
                    RelativeLayout.LayoutParams.MATCH_PARENT));
        }
        mTouchEditor.bringToFront();
        mTouchEditor.open(mTouchControls.saveLayoutJson());
    }

    private void applyTouchPrefs() {
        if (mTouchControls == null) return;
        mTouchControls.setAlpha(touchOpacity());
        mTouchControls.setUserScale(touchSize());
        int mode = touchMode();
        boolean show = mode == 1 || (mode == 0 && !mControllerSeen);
        if (show) mTouchControls.setVisibility(View.VISIBLE);
        else hideTouchControls();
    }

    // ---------------------------------------------------------------- input routing

    private boolean isPhysicalController(int source, InputDevice device) {
        if ((source & InputDevice.SOURCE_GAMEPAD) == InputDevice.SOURCE_GAMEPAD ||
            (source & InputDevice.SOURCE_JOYSTICK) == InputDevice.SOURCE_JOYSTICK) {
            return true;
        }
        if ((source & InputDevice.SOURCE_KEYBOARD) == InputDevice.SOURCE_KEYBOARD) {
            if (device != null && !device.isVirtual() && device.getKeyboardType() == InputDevice.KEYBOARD_TYPE_ALPHABETIC) {
                return true;
            }
        }
        return false;
    }

    private void hideTouchControls() {
        if (mTouchControls != null && mTouchControls.getVisibility() != View.GONE) {
            mTouchControls.setVisibility(View.GONE);
            if (!mTouchControls.isEditMode()) TouchControls.nativeTouch(0, -1, -1);
        }
    }

    private void controllerUsed() {
        if (touchMode() != 0) return;          // "always" keeps them, "never" never shows them
        mControllerSeen = true;
        hideTouchControls();
    }

    /** Keys whose press reached the game (device id << 16 | key code). Their release must reach
     *  it too, even when the settings panel opened in between: Select+Start opens the panel, and
     *  the panel used to swallow the release, so the game saw both held for good and stopped
     *  reacting to any input. */
    private final java.util.HashSet<Integer> mGameDown = new java.util.HashSet<>();
    private long mLastBackKeyMs;   /* last KEYCODE_BACK seen as a key event (see the back callback) */

    @Override
    public boolean dispatchKeyEvent(KeyEvent event) {
        final int id = (event.getDeviceId() << 16) | (event.getKeyCode() & 0xFFFF);
        if (event.getKeyCode() == KeyEvent.KEYCODE_BACK) mLastBackKeyMs = android.os.SystemClock.uptimeMillis();
        if (isEditingLayout()) {
            if (event.getAction() == KeyEvent.ACTION_UP && mGameDown.remove(id))
                return super.dispatchKeyEvent(event);
            if (event.getAction() == KeyEvent.ACTION_DOWN && mGameDown.contains(id)) return true;
            if (event.getAction() == KeyEvent.ACTION_DOWN && event.getRepeatCount() == 0
                    && (event.getKeyCode() == KeyEvent.KEYCODE_BACK
                        || event.getKeyCode() == KeyEvent.KEYCODE_ESCAPE
                        || event.getKeyCode() == KeyEvent.KEYCODE_BUTTON_B)) {
                mTouchEditor.cancel();
            }
            return true;
        }
        if (mSettings != null && mSettings.isOpen()) {
            if (event.getAction() == KeyEvent.ACTION_UP && mGameDown.remove(id))
                return super.dispatchKeyEvent(event);
            if (event.getAction() == KeyEvent.ACTION_DOWN && mGameDown.contains(id)) return true;   // auto-repeat
            return mSettings.handleKey(event);
        }
        if (event.getAction() == KeyEvent.ACTION_DOWN) mGameDown.add(id);
        else if (event.getAction() == KeyEvent.ACTION_UP) mGameDown.remove(id);
        if (isPhysicalController(event.getSource(), event.getDevice())) controllerUsed();
        return super.dispatchKeyEvent(event);
    }

    @Override
    public boolean dispatchGenericMotionEvent(MotionEvent event) {
        if (isEditingLayout()) {
            return super.dispatchGenericMotionEvent(event);
        }
        if (mSettings != null && mSettings.isOpen()) {
            // the game (paused) still follows the sticks, triggers and hat: a stick held when the
            // panel opened must be seen returning to the centre, or Aya keeps running / the
            // camera keeps turning after the panel closes until the stick is moved again
            boolean used = mSettings.handleMotion(event);
            return super.dispatchGenericMotionEvent(event) || used;
        }
        if (isPhysicalController(event.getSource(), event.getDevice())) controllerUsed();
        return super.dispatchGenericMotionEvent(event);
    }

    @Override
    public boolean dispatchTouchEvent(MotionEvent event) {
        if (!isEditingLayout() && touchMode() == 0 && mControllerSeen) {
            mControllerSeen = false;
            if (mTouchControls != null) mTouchControls.setVisibility(View.VISIBLE);
        }
        return super.dispatchTouchEvent(event);
    }

    @Override
    public void onBackPressed() {
        // older Android: keep the activity (the key event already reached the game or the panel)
    }
}
