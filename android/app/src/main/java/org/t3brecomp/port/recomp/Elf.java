package org.t3brecomp.port.recomp;

import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.Collections;
import java.util.LinkedHashSet;
import java.util.List;
import java.util.Set;

/**
 * Minimal ELF32 little-endian reader and optional PSP PRX rebaser/relocator.
 * Mirrors the structure and API of {@code class Elf} in {@code runtime/tools/analyze.py}.
 */
public final class Elf {
    public static final int ET_SCE_PRX = 0xFFA0;
    public static final int PT_LOAD = 1;
    public static final int PF_X = 1;
    public static final int SHT_PROGBITS = 1;
    public static final int SHT_NOBITS = 8;
    public static final int SHT_PRX_RELOC = 0x700000A0;
    public static final int SHF_ALLOC = 0x2;
    public static final int SHF_EXECINSTR = 0x4;
    public static final int STT_FUNC = 2;

    public static final class Section {
        public final int nameOffset;
        public final String name;
        public final long type;
        public final long flags;
        public long addr;
        public final long off;
        public final long size;
        public final long link;
        public final long info;
        public final long align;
        public final long entsize;

        public Section(
                int nameOffset,
                String name,
                long type,
                long flags,
                long addr,
                long off,
                long size,
                long link,
                long info,
                long align,
                long entsize) {
            this.nameOffset = nameOffset;
            this.name = name;
            this.type = type;
            this.flags = flags;
            this.addr = addr;
            this.off = off;
            this.size = size;
            this.link = link;
            this.info = info;
            this.align = align;
            this.entsize = entsize;
        }
    }

    public static final class Segment {
        public final long type;
        public final long off;
        public long vaddr;
        public final long paddr;
        public final long filesz;
        public final long memsz;
        public final long flags;
        public final long align;

        public Segment(
                long type,
                long off,
                long vaddr,
                long paddr,
                long filesz,
                long memsz,
                long flags,
                long align) {
            this.type = type;
            this.off = off;
            this.vaddr = vaddr;
            this.paddr = paddr;
            this.filesz = filesz;
            this.memsz = memsz;
            this.flags = flags;
            this.align = align;
        }
    }

    public static final class Symbol {
        public final long nameOffset;
        public final String name;
        public final long value;
        public final long size;
        public final int info;
        public final int other;
        public final int shndx;

        public Symbol(long nameOffset, String name, long value, long size, int info, int other, int shndx) {
            this.nameOffset = nameOffset;
            this.name = name;
            this.value = value;
            this.size = size;
            this.info = info;
            this.other = other;
            this.shndx = shndx;
        }
    }

    public final byte[] data;
    public final int type;
    public final int machine;
    public final long rawEntry;
    public long entry;
    public final long phoff;
    public final long shoff;
    public final int phentsize;
    public final int phnum;
    public final int shentsize;
    public final int shnum;
    public final int shstrndx;
    public final List<Section> sections;
    public final List<Segment> segments;
    public final PrxLoad reloc;
    public final Long base;

    public Elf(Path path) throws IOException {
        this(path, null);
    }

    public Elf(Path path, Long base) throws IOException {
        this(Files.readAllBytes(path), base);
    }

    public Elf(byte[] data, Long base) throws IOException {
        if (data == null || data.length < 52) {
            int len = data == null ? 0 : data.length;
            throw new IOException("ELF file too short: " + len + " bytes (minimum 52)");
        }
        if (data[0] != 0x7F || data[1] != 'E' || data[2] != 'L' || data[3] != 'F') {
            throw new IOException("Not an ELF file (missing 0x7F 'ELF' magic)");
        }
        if (data[4] != 1) {
            throw new IOException("Unsupported ELF class (expected ELF32, got " + u8(data, 4) + ")");
        }
        if (data[5] != 1) {
            throw new IOException("Unsupported ELF data encoding (expected little-endian, got " + u8(data, 5) + ")");
        }

        this.data = data;
        this.base = base;
        this.type = u16(data, 16);
        this.machine = u16(data, 18);
        this.rawEntry = u32(data, 24);
        this.entry = this.rawEntry;
        this.phoff = u32(data, 28);
        this.shoff = u32(data, 32);
        this.phentsize = u16(data, 42);
        this.phnum = u16(data, 44);
        this.shentsize = u16(data, 46);
        this.shnum = u16(data, 48);
        this.shstrndx = u16(data, 50);

        if (this.phnum > 0) {
            if (this.phentsize < 32) {
                throw new IOException("Invalid ELF program header entry size: " + this.phentsize);
            }
            long phEnd = this.phoff + (long) this.phnum * this.phentsize;
            if (this.phoff < 0 || phEnd > data.length) {
                throw new IOException("ELF program header table out of bounds (phoff="
                        + this.phoff + ", phnum=" + this.phnum + ", fileLen=" + data.length + ")");
            }
        }

        if (this.shnum > 0) {
            if (this.shentsize < 40) {
                throw new IOException("Invalid ELF section header entry size: " + this.shentsize);
            }
            long shEnd = this.shoff + (long) this.shnum * this.shentsize;
            if (this.shoff < 0 || shEnd > data.length) {
                throw new IOException("ELF section header table out of bounds (shoff="
                        + this.shoff + ", shnum=" + this.shnum + ", fileLen=" + data.length + ")");
            }
        }

        List<Segment> segs = new ArrayList<>(this.phnum);
        for (int i = 0; i < this.phnum; i++) {
            int o = (int) (this.phoff + (long) i * this.phentsize);
            long pType = u32(data, o);
            long pOff = u32(data, o + 4);
            long pVaddr = u32(data, o + 8);
            long pPaddr = u32(data, o + 12);
            long pFilesz = u32(data, o + 16);
            long pMemsz = u32(data, o + 20);
            long pFlags = u32(data, o + 24);
            long pAlign = u32(data, o + 28);
            if (pType == PT_LOAD && pFilesz > 0 && (pOff + pFilesz > data.length)) {
                throw new IOException("ELF PT_LOAD segment #" + i + " extends past EOF (off="
                        + pOff + ", filesz=" + pFilesz + ", fileLen=" + data.length + ")");
            }
            segs.add(new Segment(pType, pOff, pVaddr, pPaddr, pFilesz, pMemsz, pFlags, pAlign));
        }
        this.segments = Collections.unmodifiableList(segs);

        long shstrOff = -1;
        long shstrSize = 0;
        if (this.shnum > 0 && this.shstrndx < this.shnum) {
            int shstrHdrOff = (int) (this.shoff + (long) this.shstrndx * this.shentsize);
            shstrOff = u32(data, shstrHdrOff + 16);
            shstrSize = u32(data, shstrHdrOff + 20);
            if (shstrOff + shstrSize > data.length) {
                throw new IOException("ELF section string table out of bounds");
            }
        }

        List<Section> secs = new ArrayList<>(this.shnum);
        for (int i = 0; i < this.shnum; i++) {
            int o = (int) (this.shoff + (long) i * this.shentsize);
            int sNameOff = (int) u32(data, o);
            long sType = u32(data, o + 4);
            long sFlags = u32(data, o + 8);
            long sAddr = u32(data, o + 12);
            long sOff = u32(data, o + 16);
            long sSize = u32(data, o + 20);
            long sLink = u32(data, o + 24);
            long sInfo = u32(data, o + 28);
            long sAlign = u32(data, o + 32);
            long sEntsz = u32(data, o + 36);
            String sName = "";
            if (shstrOff >= 0 && sNameOff >= 0 && (long) sNameOff < shstrSize) {
                sName = readAsciiCString(data, (int) (shstrOff + sNameOff), (int) (shstrOff + shstrSize));
            }
            secs.add(new Section(sNameOff, sName, sType, sFlags, sAddr, sOff, sSize, sLink, sInfo, sAlign, sEntsz));
        }
        this.sections = Collections.unmodifiableList(secs);

        if (base != null && this.type == ET_SCE_PRX) {
            long baseU32 = base & 0xFFFFFFFFL;
            PrxLoad prx = new PrxLoad(this, baseU32);
            prx.relocate();
            this.reloc = prx;
            this.entry = (this.rawEntry + baseU32) & 0xFFFFFFFFL;
            for (Section s : this.sections) {
                s.addr = (s.addr + baseU32) & 0xFFFFFFFFL;
            }
            for (Segment seg : this.segments) {
                seg.vaddr = (seg.vaddr + baseU32) & 0xFFFFFFFFL;
            }
        } else {
            this.reloc = null;
        }
    }

    public Section sec(String name) {
        if (name == null) {
            return null;
        }
        for (Section s : sections) {
            if (name.equals(s.name)) {
                return s;
            }
        }
        return null;
    }

    public byte[] readAtVaddr(long vaddr, int n) {
        if (n < 0) {
            throw new IllegalArgumentException("Negative read length: " + n);
        }
        long v = vaddr & 0xFFFFFFFFL;
        if (reloc != null) {
            return reloc.readAtVaddr(v, n);
        }
        for (Segment seg : segments) {
            if (seg.type == PT_LOAD && v >= seg.vaddr && v < seg.vaddr + seg.filesz) {
                long off = seg.off + (v - seg.vaddr);
                if (off < 0 || off >= data.length) {
                    return null;
                }
                int avail = (int) Math.min(n, data.length - off);
                byte[] out = new byte[avail];
                System.arraycopy(data, (int) off, out, 0, avail);
                return out;
            }
        }
        return null;
    }

    public long readU32AtVaddr(long vaddr) throws IOException {
        byte[] b = readAtVaddr(vaddr, 4);
        if (b == null || b.length < 4) {
            throw new IOException("Cannot read 32-bit word at vaddr 0x" + Long.toHexString(vaddr & 0xFFFFFFFFL));
        }
        return u32(b, 0);
    }

    public byte[] sectionBytes(Section s) {
        if (s == null) {
            return new byte[0];
        }
        if (reloc != null) {
            byte[] b = readAtVaddr(s.addr, (int) s.size);
            return b != null ? b : new byte[0];
        }
        if (s.off < 0 || s.off >= data.length || s.size <= 0) {
            return new byte[0];
        }
        int len = (int) Math.min(s.size, data.length - s.off);
        byte[] out = new byte[len];
        System.arraycopy(data, (int) s.off, out, 0, len);
        return out;
    }

    public Set<Long> funcSymbols() {
        Section symtab = sec(".symtab");
        Section strtab = sec(".strtab");
        if (symtab == null || strtab == null || symtab.entsize <= 0) {
            return null;
        }
        if (symtab.off < 0 || symtab.off + symtab.size > data.length) {
            return null;
        }
        Set<Long> out = new LinkedHashSet<>();
        long count = symtab.size / symtab.entsize;
        for (long i = 0; i < count; i++) {
            int o = (int) (symtab.off + i * symtab.entsize);
            if (o + 16 > data.length) {
                break;
            }
            long stValue = u32(data, o + 4);
            int stInfo = u8(data, o + 12);
            if ((stInfo & 0xF) == STT_FUNC && stValue != 0) {
                out.add(stValue);
            }
        }
        return out;
    }

    public List<Symbol> symbols() {
        Section symtab = sec(".symtab");
        Section strtab = sec(".strtab");
        if (symtab == null || strtab == null || symtab.entsize <= 0) {
            return Collections.emptyList();
        }
        if (symtab.off < 0 || symtab.off + symtab.size > data.length
                || strtab.off < 0 || strtab.off + strtab.size > data.length) {
            return Collections.emptyList();
        }
        int count = (int) (symtab.size / symtab.entsize);
        List<Symbol> out = new ArrayList<>(count);
        for (int i = 0; i < count; i++) {
            int o = (int) (symtab.off + (long) i * symtab.entsize);
            if (o + 16 > data.length) {
                break;
            }
            long stName = u32(data, o);
            long stValue = u32(data, o + 4);
            long stSize = u32(data, o + 8);
            int stInfo = u8(data, o + 12);
            int stOther = u8(data, o + 13);
            int stShndx = u16(data, o + 14);
            String name = "";
            if (stName < strtab.size) {
                name = readAsciiCString(data, (int) (strtab.off + stName), (int) (strtab.off + strtab.size));
            }
            out.add(new Symbol(stName, name, stValue, stSize, stInfo, stOther, stShndx));
        }
        return out;
    }

    public static int u8(byte[] b, int off) {
        return b[off] & 0xFF;
    }

    public static int u16(byte[] b, int off) {
        return (b[off] & 0xFF) | ((b[off + 1] & 0xFF) << 8);
    }

    public static long u32(byte[] b, int off) {
        return ((long) b[off] & 0xFFL)
                | (((long) b[off + 1] & 0xFFL) << 8)
                | (((long) b[off + 2] & 0xFFL) << 16)
                | (((long) b[off + 3] & 0xFFL) << 24);
    }

    public static int s16(byte[] b, int off) {
        int v = u16(b, off);
        return (v & 0x8000) != 0 ? (v - 0x10000) : v;
    }

    public static void putU32(byte[] b, int off, long val) {
        b[off] = (byte) (val & 0xFFL);
        b[off + 1] = (byte) ((val >>> 8) & 0xFFL);
        b[off + 2] = (byte) ((val >>> 16) & 0xFFL);
        b[off + 3] = (byte) ((val >>> 24) & 0xFFL);
    }

    private static String readAsciiCString(byte[] data, int start, int limit) {
        int end = start;
        int max = Math.min(limit, data.length);
        while (end < max && data[end] != 0) {
            end++;
        }
        return new String(data, start, end - start, StandardCharsets.US_ASCII);
    }
}
