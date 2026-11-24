package org.t3brecomp.port;

import org.libsdl.app.SDLActivity;

/** SDL3 activity: loads libSDL3.so and libmain.so (the runtime). The runtime itself dlopens
 *  libgame.so, the game code recompiled from the player's disc. */
public class GameActivity extends SDLActivity {
    @Override
    protected String[] getLibraries() {
        return new String[] { "SDL3", "main" };
    }
}
