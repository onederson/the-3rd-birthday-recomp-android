package org.t3brecomp.port.recomp;

import java.io.IOException;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.List;

/**
 * PSP PRX loader: rebases a relocatable PRX to a load base and applies its type-A relocations
 * (section type 0x700000A0), producing a flat memory image identical to {@code runtime/tools/prxload.py}.
 */
public final class PrxLoad {
    public static final int R_MIPS_NONE = 0;
    public static final int R_MIPS_16 = 1;
    public static final int R_MIPS_32 = 2;
    public static final int R_MIPS_26 = 4;
    public static final int R_MIPS_HI16 = 5;
    public static final int R_MIPS_LO16 = 6;
    public static final int R_MIPS_GPREL16 = 7;

    private static final long MAX_IMAGE_SIZE = 512L * 1024L * 1024L;

    private final byte[] elfData;
    private final List<Elf.Section> sections;
    private final long[] segVaddr;
    private final long base;
    private final long lo;
    private final byte[] mem;
    public final long entry;

    public PrxLoad(Path elfPath, long base) throws IOException {
        this(new Elf(elfPath, null), base);
    }

    public PrxLoad(Elf rawElf, long base) throws IOException {
        if (rawElf == null) {
            throw new IllegalArgumentException("rawElf must not be null");
        }
        if (rawElf.reloc != null) {
            throw new IllegalArgumentException("Expected non-relocated Elf instance");
        }
        this.elfData = rawElf.data;
        this.sections = rawElf.sections;
        this.base = base & 0xFFFFFFFFL;
        this.entry = rawElf.rawEntry;

        List<Elf.Segment> loads = new ArrayList<>();
        for (Elf.Segment s : rawElf.segments) {
            if (s.type == Elf.PT_LOAD) {
                loads.add(s);
            }
        }
        if (loads.isEmpty()) {
            throw new IOException("ELF contains no PT_LOAD segments");
        }

        this.segVaddr = new long[loads.size()];
        long end = 0;
        for (int i = 0; i < loads.size(); i++) {
            Elf.Segment s = loads.get(i);
            long vaddr = this.base + s.vaddr;
            this.segVaddr[i] = vaddr;
            long segEnd = vaddr + s.memsz;
            if (segEnd > end) {
                end = segEnd;
            }
        }

        this.lo = this.base;
        long imageSize = end - this.lo;
        if (imageSize < 0 || imageSize > MAX_IMAGE_SIZE) {
            throw new IOException("Invalid PRX flat image size: " + imageSize);
        }
        this.mem = new byte[(int) imageSize];

        for (Elf.Segment s : loads) {
            long dst = (this.base + s.vaddr) - this.lo;
            if (s.filesz > 0) {
                if (s.off < 0 || s.off + s.filesz > this.elfData.length) {
                    throw new IOException("PT_LOAD segment file range out of bounds");
                }
                if (dst < 0 || dst + s.filesz > this.mem.length) {
                    throw new IOException("PT_LOAD segment memory range out of image bounds (filesz="
                            + s.filesz + ", memsz=" + s.memsz + ")");
                }
                System.arraycopy(this.elfData, (int) s.off, this.mem, (int) dst, (int) s.filesz);
            }
        }
    }

    public long base() {
        return base;
    }

    public long lo() {
        return lo;
    }

    public int memLength() {
        return mem.length;
    }

    public byte[] mem() {
        return mem;
    }

    public byte[] readAtVaddr(long vaddr, int n) {
        if (vaddr < lo || vaddr >= lo + mem.length) {
            return null;
        }
        int off = (int) (vaddr - lo);
        int avail = Math.min(n, mem.length - off);
        byte[] out = new byte[avail];
        System.arraycopy(mem, off, out, 0, avail);
        return out;
    }

    public long r32(long addr) throws IOException {
        long o = addr - lo;
        if (o < 0 || o + 4 > mem.length) {
            throw new IOException("PRX read32 out of bounds at 0x" + Long.toHexString(addr));
        }
        return Elf.u32(mem, (int) o);
    }

    public void w32(long addr, long val) throws IOException {
        long o = addr - lo;
        if (o < 0 || o + 4 > mem.length) {
            throw new IOException("PRX write32 out of bounds at 0x" + Long.toHexString(addr));
        }
        Elf.putU32(mem, (int) o, val & 0xFFFFFFFFL);
    }

    public int relocate() throws IOException {
        int total = 0;
        for (Elf.Section sec : sections) {
            if (sec.type != Elf.SHT_PRX_RELOC) {
                continue;
            }
            if (sec.off < 0 || sec.off + sec.size > elfData.length) {
                throw new IOException("PRX relocation section out of bounds (off="
                        + sec.off + ", size=" + sec.size + ")");
            }
            int n = (int) (sec.size / 8L);
            long[] offsets = new long[n];
            long[] infos = new long[n];
            for (int r = 0; r < n; r++) {
                int pos = (int) (sec.off + (long) r * 8L);
                offsets[r] = Elf.u32(elfData, pos);
                infos[r] = Elf.u32(elfData, pos + 4);
            }
            applyRelocations(offsets, infos, n);
            total += n;
        }
        return total;
    }

    private void applyRelocations(long[] offsets, long[] infos, int n) throws IOException {
        int nseg = segVaddr.length;
        for (int r = 0; r < n; r++) {
            long offset = offsets[r];
            long info = infos[r];
            int rtype = (int) (info & 0xFL);
            int ofsSeg = (int) ((info >>> 8) & 0xFFL);
            int addrSeg = (int) ((info >>> 16) & 0xFFL);
            if (ofsSeg >= nseg) {
                continue;
            }
            long addr = offset + segVaddr[ofsSeg];
            long relocateTo = addrSeg < nseg ? segVaddr[addrSeg] : 0L;
            long op = r32(addr);

            switch (rtype) {
                case R_MIPS_32:
                    op = (op + relocateTo) & 0xFFFFFFFFL;
                    break;
                case R_MIPS_26:
                    op = (op & 0xFC000000L) | (((op & 0x03FFFFFFL) + (relocateTo >>> 2)) & 0x03FFFFFFL);
                    break;
                case R_MIPS_HI16: {
                    long cur = (op & 0xFFFFL) << 16;
                    for (int t = r + 1; t < n; t++) {
                        int tType = (int) (infos[t] & 0xFL);
                        if (tType == R_MIPS_HI16) {
                            continue;
                        }
                        int loOfsSeg = (int) ((infos[t] >>> 8) & 0xFFL);
                        if (loOfsSeg >= nseg) {
                            throw new IOException("R_MIPS_HI16 target segment out of bounds: " + loOfsSeg);
                        }
                        long loOp = r32(offsets[t] + segVaddr[loOfsSeg]);
                        long s16 = (loOp & 0x8000L) != 0 ? (loOp & 0xFFFFL) - 0x10000L : (loOp & 0xFFFFL);
                        cur = (cur + s16 + relocateTo) & 0xFFFFFFFFL;
                        long hi = ((cur >>> 16) + ((cur & 0x8000L) != 0 ? 1L : 0L)) & 0xFFFFL;
                        op = (op & 0xFFFF0000L) | hi;
                        break;
                    }
                    break;
                }
                case R_MIPS_LO16:
                case R_MIPS_16:
                    op = (op & 0xFFFF0000L) | (((op & 0xFFFFL) + relocateTo) & 0xFFFFL);
                    break;
                case R_MIPS_GPREL16:
                case R_MIPS_NONE:
                default:
                    break;
            }
            w32(addr, op);
        }
    }

    public void writeImage(Path outPath) throws IOException {
        Path parent = outPath.toAbsolutePath().getParent();
        if (parent != null) {
            Files.createDirectories(parent);
        }
        Files.write(outPath, mem);
    }
}
