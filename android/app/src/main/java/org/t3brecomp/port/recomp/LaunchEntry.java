package org.t3brecomp.port.recomp;

import java.io.IOException;
import java.nio.file.Path;

/**
 * Computes the rebased entry point matching {@code tools/write_launch_cfg.py}.
 */
public final class LaunchEntry {
    private LaunchEntry() {
    }

    public static long computeEntry(Path elfPath, long base) throws IOException {
        Elf elf = new Elf(elfPath, null);
        return computeEntry(elf, base);
    }

    public static long computeEntry(Elf elf, long base) {
        if (elf == null) {
            throw new IllegalArgumentException("elf must not be null");
        }
        long b = base & 0xFFFFFFFFL;
        if (elf.type == Elf.ET_SCE_PRX) {
            return (elf.rawEntry + b) & 0xFFFFFFFFL;
        }
        return elf.rawEntry & 0xFFFFFFFFL;
    }

    public static String formatHex(long entry) {
        return String.format("%08X", entry & 0xFFFFFFFFL);
    }

    public static String formatEntryLine(long entry) {
        return "entry=" + formatHex(entry);
    }
}
