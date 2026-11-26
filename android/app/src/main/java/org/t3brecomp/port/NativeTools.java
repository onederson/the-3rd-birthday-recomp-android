package org.t3brecomp.port;

/**
 * Native helper routines implemented in libmain.so.
 *
 * <p>Note: libmain.so is already loaded by SDL (via {@link GameActivity#getLibraries()}) before any
 * app/recompiler code runs, so this class intentionally omits a {@code System.loadLibrary("main")}
 * static initializer. Callers outside GameActivity must ensure SDL/libmain.so is loaded first.
 */
public final class NativeTools {
    private NativeTools() {}

    /**
     * Extracts and decrypts {@code PSP_GAME/SYSDIR/EBOOT.BIN} from a PSP ISO9660 disc image to
     * {@code outElfPath}.
     *
     * @return {@code null} on success, or a short error message on failure.
     */
    public static native String decryptEboot(String isoPath, String outElfPath);
}
