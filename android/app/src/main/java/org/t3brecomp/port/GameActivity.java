package org.t3brecomp.port;

import android.content.SharedPreferences;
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
                if (mSettings != null && mSettings.isOpen()) mSettings.close();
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
        if (a == null) throw new IllegalStateException("no activity");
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

    @Override public int touchMode() { return mPrefs.getInt("touch_mode", 0); }
    @Override public float touchOpacity() { return mPrefs.getFloat("touch_opacity", 1.0f); }
    @Override public float touchSize() { return mPrefs.getFloat("touch_size", 1.0f); }
    @Override public void setTouchMode(int m) { mPrefs.edit().putInt("touch_mode", m).apply(); applyTouchPrefs(); }
    @Override public void setTouchOpacity(float a) { mPrefs.edit().putFloat("touch_opacity", a).apply(); applyTouchPrefs(); }
    @Override public void setTouchSize(float s) { mPrefs.edit().putFloat("touch_size", s).apply(); applyTouchPrefs(); }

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
            TouchControls.nativeTouch(0, -1, -1);
        }
    }

    private void controllerUsed() {
        if (touchMode() != 0) return;          // "always" keeps them, "never" never shows them
        mControllerSeen = true;
        hideTouchControls();
    }

    @Override
    public boolean dispatchKeyEvent(KeyEvent event) {
        if (mSettings != null && mSettings.isOpen()) return mSettings.handleKey(event);
        if (isPhysicalController(event.getSource(), event.getDevice())) controllerUsed();
        return super.dispatchKeyEvent(event);
    }

    @Override
    public boolean dispatchGenericMotionEvent(MotionEvent event) {
        if (mSettings != null && mSettings.isOpen() && mSettings.handleMotion(event)) return true;
        if (isPhysicalController(event.getSource(), event.getDevice())) controllerUsed();
        return super.dispatchGenericMotionEvent(event);
    }

    @Override
    public boolean dispatchTouchEvent(MotionEvent event) {
        if (touchMode() == 0 && mControllerSeen) {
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
