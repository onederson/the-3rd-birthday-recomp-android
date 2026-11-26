package org.t3brecomp.port.recomp;

import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.List;
import java.util.Map;
import java.util.NavigableMap;
import java.util.TreeMap;

/**
 * Parses a PSP PRX import table from a rebased+relocated image and maps each import stub
 * address to (library name, NID), matching {@code runtime/tools/imports.py}.
 */
public final class Imports {
    public static final class ImportEntry {
        public final String lib;
        public final long nid;

        public ImportEntry(String lib, long nid) {
            this.lib = lib;
            this.nid = nid & 0xFFFFFFFFL;
        }
    }

    private Imports() {
    }

    public static NavigableMap<Long, ImportEntry> parseImports(Elf elf) throws IOException {
        if (elf == null) {
            throw new IllegalArgumentException("elf must not be null");
        }

        long libstub;
        long libstubend;

        Elf.Section mi = elf.sec(".rodata.sceModuleInfo");
        if (mi != null) {
            byte[] b = elf.readAtVaddr(mi.addr, 52);
            if (b == null || b.length < 52) {
                throw new IOException(".rodata.sceModuleInfo truncated at 0x" + Long.toHexString(mi.addr));
            }
            libstub = Elf.u32(b, 44);
            libstubend = Elf.u32(b, 48);
        } else {
            long[] range = findMemoryRange(elf);
            long minVaddr = range[0];
            long maxVaddr = range[1];
            List<Long> foundStubs = new ArrayList<>();

            for (long addr = minVaddr; addr < maxVaddr - 28L; addr += 4L) {
                byte[] e = elf.readAtVaddr(addr, 28);
                if (e == null || e.length < 28) {
                    continue;
                }
                long namePtr = Elf.u32(e, 0);
                int size = Elf.u8(e, 8);
                int numFuncs = Elf.u16(e, 10);
                long nidData = Elf.u32(e, 12);
                long firstSym = Elf.u32(e, 16);

                if (size == 5 && numFuncs > 0 && numFuncs < 2048) {
                    if (namePtr >= minVaddr && namePtr < maxVaddr
                            && nidData >= minVaddr && nidData < maxVaddr
                            && firstSym >= minVaddr && firstSym < maxVaddr) {
                        foundStubs.add(addr);
                    }
                }
            }

            if (foundStubs.isEmpty()) {
                throw new IOException("No PspLibStubEntry import tables found in ELF memory");
            }
            libstub = foundStubs.get(0);
            libstubend = foundStubs.get(foundStubs.size() - 1) + 20L;
        }

        NavigableMap<Long, ImportEntry> stubs = new TreeMap<>();
        long pos = libstub;
        while (pos < libstubend) {
            byte[] e = elf.readAtVaddr(pos, 28);
            if (e == null || e.length < 28) {
                break;
            }
            long namePtr = Elf.u32(e, 0);
            int size = Elf.u8(e, 8);
            int numFuncs = Elf.u16(e, 10);
            long nidData = Elf.u32(e, 12);
            long firstSym = Elf.u32(e, 16);
            if (size == 0) {
                break;
            }
            String libname = namePtr != 0 ? readCString(elf, namePtr) : "(null)";
            if (numFuncs > 0 && nidData != 0) {
                for (int i = 0; i < numFuncs; i++) {
                    long nid = elf.readU32AtVaddr(nidData + (long) i * 4L);
                    long stubAddr = (firstSym + (long) i * 8L) & 0xFFFFFFFFL;
                    stubs.put(stubAddr, new ImportEntry(libname, nid));
                }
            }
            pos += (long) size * 4L;
        }
        return stubs;
    }

    private static long[] findMemoryRange(Elf elf) {
        long minVaddr = Long.MAX_VALUE;
        long maxVaddr = Long.MIN_VALUE;
        boolean found = false;

        for (Elf.Section sec : elf.sections) {
            if (sec.addr > 0 && sec.size > 0) {
                minVaddr = Math.min(minVaddr, sec.addr);
                maxVaddr = Math.max(maxVaddr, sec.addr + sec.size);
                found = true;
            }
        }

        if (!found) {
            for (Elf.Segment seg : elf.segments) {
                if (seg.type == Elf.PT_LOAD && seg.memsz > 0) {
                    minVaddr = Math.min(minVaddr, seg.vaddr);
                    maxVaddr = Math.max(maxVaddr, seg.vaddr + seg.memsz);
                    found = true;
                }
            }
        }

        if (!found) {
            minVaddr = 0x08804040L;
            maxVaddr = minVaddr + elf.data.length;
        }
        return new long[]{minVaddr, maxVaddr};
    }

    private static String readCString(Elf elf, long vaddr) throws IOException {
        byte[] buf = new byte[256];
        int len = 0;
        long a = vaddr;
        // Bound string length to prevent unbounded loops on corrupt images.
        while (len < 4096) {
            byte[] ch = elf.readAtVaddr(a, 1);
            if (ch == null || ch.length == 0 || ch[0] == 0) {
                break;
            }
            if (len == buf.length) {
                byte[] next = new byte[buf.length * 2];
                System.arraycopy(buf, 0, next, 0, len);
                buf = next;
            }
            buf[len++] = ch[0];
            a++;
        }
        if (len >= 4096) {
            throw new IOException("Unterminated import library name string at 0x" + Long.toHexString(vaddr));
        }
        return new String(buf, 0, len, StandardCharsets.ISO_8859_1);
    }

    public static String toToml(Map<Long, ImportEntry> stubs) {
        StringBuilder sb = new StringBuilder();
        sb.append("# Import map emitted by tools/imports.py: stub address -> (library, NID).\n");
        TreeMap<Long, ImportEntry> sorted = stubs instanceof TreeMap
                ? (TreeMap<Long, ImportEntry>) stubs
                : new TreeMap<>(stubs);
        for (Map.Entry<Long, ImportEntry> entry : sorted.entrySet()) {
            long addr = entry.getKey() & 0xFFFFFFFFL;
            ImportEntry imp = entry.getValue();
            sb.append("\n[[import]]\n");
            sb.append(String.format("stub = 0x%08x\n", addr));
            sb.append("lib = \"").append(imp.lib).append("\"\n");
            sb.append(String.format("nid = 0x%08x\n", imp.nid & 0xFFFFFFFFL));
        }
        return sb.toString();
    }

    public static void writeToml(Map<Long, ImportEntry> stubs, Path outPath) throws IOException {
        Path parent = outPath.toAbsolutePath().getParent();
        if (parent != null) {
            Files.createDirectories(parent);
        }
        // Files.writeString needs Android 13 (API 33); the app runs from Android 10 (API 29)
        Files.write(outPath, toToml(stubs).getBytes(StandardCharsets.ISO_8859_1));
    }
}
