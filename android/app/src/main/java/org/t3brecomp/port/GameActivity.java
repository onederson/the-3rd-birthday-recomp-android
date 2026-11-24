package org.t3brecomp.port;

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
public class GameActivity extends SDLActivity {
    private TouchControls mTouchControls;

    @Override
    protected String[] getLibraries() {
        return new String[] { "SDL3", "main" };
    }

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);

        if (mLayout != null) {
            mTouchControls = new TouchControls(this);
            mLayout.addView(mTouchControls, new RelativeLayout.LayoutParams(
                    RelativeLayout.LayoutParams.MATCH_PARENT,
                    RelativeLayout.LayoutParams.MATCH_PARENT));
        }

        // Back (button or gesture) opens the game's settings menu: the runtime gets it as a key
        // event. From Android 13 (and always when targeting 36) the system would otherwise
        // close the activity on Back without asking SDLActivity.onBackPressed.
        if (Build.VERSION.SDK_INT >= 33) {
            OnBackInvokedCallback consume = () -> { };
            getOnBackInvokedDispatcher().registerOnBackInvokedCallback(
                    OnBackInvokedDispatcher.PRIORITY_DEFAULT, consume);
        }
    }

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

    @Override
    public boolean dispatchKeyEvent(KeyEvent event) {
        if (isPhysicalController(event.getSource(), event.getDevice())) {
            hideTouchControls();
        }
        return super.dispatchKeyEvent(event);
    }

    @Override
    public boolean dispatchGenericMotionEvent(MotionEvent event) {
        if (isPhysicalController(event.getSource(), event.getDevice())) {
            hideTouchControls();
        }
        return super.dispatchGenericMotionEvent(event);
    }

    @Override
    public boolean dispatchTouchEvent(MotionEvent event) {
        if (mTouchControls != null && mTouchControls.getVisibility() != View.VISIBLE) {
            mTouchControls.setVisibility(View.VISIBLE);
        }
        return super.dispatchTouchEvent(event);
    }

    @Override
    public void onBackPressed() {
        // older Android: keep the activity (the key event already reached the game)
    }
}
