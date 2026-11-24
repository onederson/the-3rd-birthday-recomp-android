package org.t3brecomp.port;

import android.os.Build;
import android.os.Bundle;
import android.window.OnBackInvokedCallback;
import android.window.OnBackInvokedDispatcher;

import org.libsdl.app.SDLActivity;

/** SDL3 activity: loads libSDL3.so and libmain.so (the runtime). The runtime itself dlopens
 *  libgame.so, the game code recompiled from the player's disc. */
public class GameActivity extends SDLActivity {
    @Override
    protected String[] getLibraries() {
        return new String[] { "SDL3", "main" };
    }

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        // Back (button or gesture) opens the game's settings menu: the runtime gets it as a key
        // event. From Android 13 (and always when targeting 36) the system would otherwise
        // close the activity on Back without asking SDLActivity.onBackPressed.
        if (Build.VERSION.SDK_INT >= 33) {
            OnBackInvokedCallback consume = () -> { };
            getOnBackInvokedDispatcher().registerOnBackInvokedCallback(
                    OnBackInvokedDispatcher.PRIORITY_DEFAULT, consume);
        }
    }

    @Override
    public void onBackPressed() {
        // older Android: keep the activity (the key event already reached the game)
    }
}
