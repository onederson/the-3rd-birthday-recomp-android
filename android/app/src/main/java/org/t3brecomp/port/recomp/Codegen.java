package org.t3brecomp.port.recomp;

import java.io.BufferedReader;
import java.io.BufferedWriter;
import java.io.IOException;
import java.io.Writer;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.ArrayDeque;
import java.util.ArrayList;
import java.util.Collections;
import java.util.Deque;
import java.util.HashMap;
import java.util.HashSet;
import java.util.List;
import java.util.Map;
import java.util.NavigableMap;
import java.util.Set;
import java.util.TreeSet;

/**
 * Allegrex -> C codegen, ported from {@code runtime/tools/codegen.py}.
 * Streams generated C directly to a {@link Writer} without holding the entire file in memory.
 */
public final class Codegen {
    private static final int IO_BUF_SIZE = 65536;
    private static final char[] HEX = "0123456789abcdef".toCharArray();
    private static final String EAT = " s->vfpuCtrl[0]=0xe4u; s->vfpuCtrl[1]=0xe4u; s->vfpuCtrl[2]=0u;";
    private static final String EAT_TRIM = "s->vfpuCtrl[0]=0xe4u; s->vfpuCtrl[1]=0xe4u; s->vfpuCtrl[2]=0u;";

    private static final String[] VFPU_CST_LITS = {
            "0.0f", "3.40282347e+38f", "1.41421354f", "0.707106769f",
            "1.12837911f", "0.636619747f", "0.318309873f", "0.785398185f",
            "1.57079637f", "3.14159274f", "2.71828175f", "1.44269502f",
            "0.434294492f", "0.693147182f", "2.30258512f", "6.28318548f",
            "0.52359879f", "0.30103001f", "3.32192802f", "0.866025388f",
            "0.0f", "0.0f", "0.0f", "0.0f",
            "0.0f", "0.0f", "0.0f", "0.0f",
            "0.0f", "0.0f", "0.0f", "0.0f"
    };

    private static final String SR_TO_W =
            "static uint32_t sr_to_w(float x, uint32_t fn) {\n"
            + "    if (isnan(x) || isinf(x)) return (isinf(x) && x < 0.0f) ? 0x80000000u : 0x7FFFFFFFu;\n"
            + "    int32_t r;\n"
            + "    switch (fn) {\n"
            + "        case 0x0C: r = (int32_t)floorf(x + 0.5f); break;\n"
            + "        case 0x0D: if (x >= 0.0f) { r = (int32_t)floorf(x); if (r == (int32_t)0x80000000) r = 0x7FFFFFFF; } else r = (int32_t)ceilf(x); break;\n"
            + "        case 0x0E: r = (int32_t)ceilf(x); break;\n"
            + "        case 0x0F: r = (int32_t)floorf(x); break;\n"
            + "        default:   r = (int32_t)nearbyintf(x); break;\n"
            + "    }\n"
            + "    return (uint32_t)r;\n"
            + "}";

    public static final class Patch {
        public final int index;
        public final long word;

        public Patch(int index, long word) {
            this.index = index;
            this.word = word & 0xFFFFFFFFL;
        }
    }

    public static final class HooksConfig {
        public final Set<Long> hooks;
        public final Map<Long, Patch> patches;

        public HooksConfig(Set<Long> hooks, Map<Long, Patch> patches) {
            this.hooks = hooks;
            this.patches = patches;
        }
    }

    public static final class StubInfo {
        public final long addr;
        public final String reason;

        public StubInfo(long addr, String reason) {
            this.addr = addr;
            this.reason = reason;
        }
    }

    public static final class Result {
        public final int emittedCount;
        public final int totalCount;
        public final List<StubInfo> stubbed;

        public Result(int emittedCount, int totalCount, List<StubInfo> stubbed) {
            this.emittedCount = emittedCount;
            this.totalCount = totalCount;
            this.stubbed = stubbed;
        }
    }

    private static final class UnsupportedException extends RuntimeException {
        UnsupportedException(String msg) {
            super(msg);
        }
    }

    private static final class Effect {
        String stmt;
        String storeAddr;
        int storeSize;

        void set(String stmt, String storeAddr, int storeSize) {
            this.stmt = stmt;
            this.storeAddr = storeAddr;
            this.storeSize = storeSize;
        }
    }

    private static final class Range {
        final long lo;
        final long hi;

        Range(long lo, long hi) {
            this.lo = lo;
            this.hi = hi;
        }
    }

    private Codegen() {
    }

    public static HooksConfig parseHooksFile(Path hooksPath) throws IOException {
        if (hooksPath == null) {
            return new HooksConfig(Collections.<Long>emptySet(), Collections.<Long, Patch>emptyMap());
        }
        String text = new String(Files.readAllBytes(hooksPath), StandardCharsets.UTF_8);
        return parseHooks(text);
    }

    public static HooksConfig parseHooks(String hooksText) {
        Set<Long> hooks = new HashSet<>();
        Map<Long, Patch> patches = new HashMap<>();
        if (hooksText == null) {
            return new HooksConfig(hooks, patches);
        }
        String trimmed = hooksText.trim();
        if (trimmed.isEmpty()) {
            return new HooksConfig(hooks, patches);
        }
        String[] parts = trimmed.split(",");
        for (int i = 0; i < parts.length; i++) {
            String h = parts[i].trim();
            if (h.isEmpty()) {
                continue;
            }
            if (h.startsWith("p")) {
                int at = h.indexOf('@');
                int eq = h.indexOf('=', at + 1);
                if (at <= 1 || eq <= at + 1) {
                    throw new IllegalArgumentException("Invalid patch spec: " + h);
                }
                int idx = Integer.parseInt(h.substring(1, at));
                long addr = parseHex(h.substring(at + 1, eq));
                long word = parseHex(h.substring(eq + 1));
                patches.put(addr, new Patch(idx, word));
            } else {
                hooks.add(parseHex(h));
            }
        }
        return new HooksConfig(hooks, patches);
    }

    /**
     * Minimal streaming reader for {@code functions.toml} generated by {@code analyze.py} / {@link Analyze}.
     * Collects addresses of entries with {@code kind = "function"}.
     */
    public static Set<Long> loadFunctionAddrsFromToml(Path tomlPath) throws IOException {
        Set<Long> out = new HashSet<>(32768);
        boolean inFunc = false;
        boolean hasAddr = false;
        long curAddr = 0L;
        String curKind = null;

        try (BufferedReader br = new BufferedReader(Files.newBufferedReader(tomlPath, StandardCharsets.UTF_8), IO_BUF_SIZE)) {
            String raw;
            while ((raw = br.readLine()) != null) {
                String line = stripTomlComment(raw).trim();
                if (line.isEmpty()) {
                    continue;
                }
                if ("[[function]]".equals(line)) {
                    if (inFunc && hasAddr && "function".equals(curKind)) {
                        out.add(curAddr);
                    }
                    inFunc = true;
                    hasAddr = false;
                    curAddr = 0L;
                    curKind = null;
                    continue;
                }
                if (!inFunc) {
                    continue;
                }
                int eq = line.indexOf('=');
                if (eq <= 0) {
                    continue;
                }
                String key = line.substring(0, eq).trim();
                String val = line.substring(eq + 1).trim();
                if ("addr".equals(key)) {
                    curAddr = parseTomlAddr(val);
                    hasAddr = true;
                } else if ("kind".equals(key)) {
                    curKind = unquoteTomlString(val);
                }
            }
        }
        if (inFunc && hasAddr && "function".equals(curKind)) {
            out.add(curAddr);
        }
        return out;
    }

    public interface ProgressListener {
        void onProgress(int done, int total);
    }

    public static Result generate(
            Elf elf,
            Path tomlPath,
            HooksConfig hooksCfg,
            Path outCPath) throws IOException {
        Set<Long> rawKnown = loadFunctionAddrsFromToml(tomlPath);
        return generate(elf, rawKnown, hooksCfg, outCPath, null);
    }

    public static Result generate(
            Elf elf,
            Set<Long> rawKnown,
            HooksConfig hooksCfg,
            Path outCPath) throws IOException {
        return generate(elf, rawKnown, hooksCfg, outCPath, null);
    }

    public static Result generate(
            Elf elf,
            Set<Long> rawKnown,
            HooksConfig hooksCfg,
            Path outCPath,
            ProgressListener progress) throws IOException {
        Path parent = outCPath.toAbsolutePath().getParent();
        if (parent != null) {
            Files.createDirectories(parent);
        }

        List<Range> ranges = new ArrayList<>();
        for (Elf.Segment seg : elf.segments) {
            if (seg.type == Elf.PT_LOAD) {
                ranges.add(new Range(seg.vaddr, seg.vaddr + seg.memsz));
            }
        }

        TreeSet<Long> sortedKnown = new TreeSet<>();
        for (Long aObj : rawKnown) {
            long a = aObj & 0xFFFFFFFFL;
            if (inRanges(a, ranges)) {
                sortedKnown.add(a);
            }
        }

        Elf.Section stub = elf.sec(".sceStub.text");
        Map<Long, Imports.ImportEntry> impmap = Collections.emptyMap();
        if (elf.reloc != null) {
            try {
                NavigableMap<Long, Imports.ImportEntry> parsed = Imports.parseImports(elf);
                if (parsed != null) {
                    impmap = parsed;
                }
            } catch (Exception e) {
                System.err.println("warning: import table parse failed: " + e.getMessage());
            }
        }

        Set<Long> hooks = hooksCfg != null ? hooksCfg.hooks : Collections.<Long>emptySet();
        Map<Long, Patch> patches = hooksCfg != null ? hooksCfg.patches : Collections.<Long, Patch>emptyMap();

        List<Long> emitted = new ArrayList<>(sortedKnown.size());
        List<StubInfo> stubbed = new ArrayList<>();

        StringBuilder buf = new StringBuilder(16384);
        Effect eff = new Effect();

        try (BufferedWriter w = new BufferedWriter(Files.newBufferedWriter(outCPath, StandardCharsets.US_ASCII), IO_BUF_SIZE)) {
            buf.append("/* Generated by tools/codegen.py. Do not edit by hand. */\n");
            buf.append("#include \"recomp.h\"\n");
            buf.append("#include <math.h>\n");
            buf.append("#include <string.h>\n\n");
            buf.append(SR_TO_W).append("\n\n");
            flushIfLarge(w, buf);

            for (Long aObj : sortedKnown) {
                long a = aObj;
                buf.append("void f_");
                appendHex8(buf, a);
                buf.append("(CpuState *s);\n");
                flushIfLarge(w, buf);
            }
            buf.append('\n');

            // Scratch collections reused across functions
            TreeSet<Long> insns = new TreeSet<>();
            Set<Long> labels = new HashSet<>();
            Set<Long> seen = new HashSet<>();
            Set<Long> consumed = new HashSet<>();
            Deque<Long> stack = new ArrayDeque<>();
            StringBuilder fnBuf = new StringBuilder(4096);

            int fnDone = 0;
            int fnTotal = sortedKnown.size();
            for (Long aObj : sortedKnown) {
                if (Thread.currentThread().isInterrupted()) {
                    throw new java.io.InterruptedIOException("codegen cancelled");
                }
                long a = aObj;
                boolean isStubAddr = stub != null
                        ? (a >= stub.addr && a < stub.addr + stub.size)
                        : impmap.containsKey(a);
                if (isStubAddr) {
                    long r0 = read32(elf, a);
                    long w0 = (r0 <= 0L) ? 0x03E00008L : r0;
                    long r1 = read32(elf, (a + 4L) & 0xFFFFFFFFL);
                    long w1 = (r1 < 0L) ? 0L : r1;
                    Imports.ImportEntry imp = impmap.get(a);
                    if (imp != null) {
                        buf.append("void f_");
                        appendHex8(buf, a);
                        buf.append("(CpuState *s) {  /* import: ").append(imp.lib).append(" nid 0x");
                        appendHex8(buf, imp.nid);
                        buf.append(" */\n");
                        buf.append("    sr_begin(s, 0x");
                        appendHex8(buf, a);
                        buf.append("u, 0x");
                        appendHex8(buf, w0);
                        buf.append("u); sr_end(s, 0u, 0);\n");
                        buf.append("    sr_begin(s, 0x");
                        appendHex8(buf, (a + 4L) & 0xFFFFFFFFL);
                        buf.append("u, 0x");
                        appendHex8(buf, w1);
                        buf.append("u);\n");
                        buf.append("    sr_syscall(s, 0x");
                        appendHex8(buf, imp.nid);
                        buf.append("u);\n");
                        buf.append("    sr_end(s, 0u, 0);\n");
                        buf.append("}\n\n");
                    } else {
                        buf.append("void f_");
                        appendHex8(buf, a);
                        buf.append("(CpuState *s) {  /* import stub -> HLE boundary */\n");
                        buf.append("    sr_begin(s, 0x");
                        appendHex8(buf, a);
                        buf.append("u, 0x");
                        appendHex8(buf, w0);
                        buf.append("u); sr_end(s, 0u, 0);\n");
                        buf.append("    sr_hle_call(s, 0u);\n");
                        buf.append("}\n\n");
                    }
                    emitted.add(a);
                    flushIfLarge(w, buf);
                    fnDone++;
                    if (progress != null && (fnDone == fnTotal || (fnDone & 63) == 0)) {
                        progress.onProgress(fnDone, fnTotal);
                    }
                    continue;
                }

                fnBuf.setLength(0);
                try {
                    emitFunction(elf, a, ranges, sortedKnown, hooks, patches,
                            insns, labels, seen, consumed, stack, eff, fnBuf);
                    buf.append(fnBuf);
                    emitted.add(a);
                } catch (UnsupportedException e) {
                    String reason = e.getMessage().replace('"', '\'');
                    buf.append("void f_");
                    appendHex8(buf, a);
                    buf.append("(CpuState *s) {  /* untranslatable: ").append(reason).append(" */\n");
                    buf.append("    sr_unimplemented(0x");
                    appendHex8(buf, a);
                    buf.append("u, \"").append(reason).append("\");\n");
                    buf.append("}\n\n");
                    emitted.add(a);
                    stubbed.add(new StubInfo(a, reason));
                    System.err.println("skip 0x" + hex8(a) + ": " + e.getMessage());
                }
                flushIfLarge(w, buf);
                fnDone++;
                if (progress != null && (fnDone == fnTotal || (fnDone & 63) == 0)) {
                    progress.onProgress(fnDone, fnTotal);
                }
            }

            buf.append("void sr_register_all(void) {\n");
            for (int i = 0, n = emitted.size(); i < n; i++) {
                long a = emitted.get(i);
                buf.append("    sr_register(0x");
                appendHex8(buf, a);
                buf.append("u, f_");
                appendHex8(buf, a);
                buf.append(");\n");
                flushIfLarge(w, buf);
            }
            buf.append("}\n");
            if (buf.length() > 0) {
                w.write(buf.toString());
                buf.setLength(0);
            }
        }

        if (!stubbed.isEmpty()) {
            Path stubsPath = (parent != null ? parent : outCPath.toAbsolutePath().getParent()).resolve("stubs.txt");
            try (BufferedWriter sw = new BufferedWriter(Files.newBufferedWriter(stubsPath, StandardCharsets.US_ASCII))) {
                for (int i = 0; i < stubbed.size(); i++) {
                    StubInfo st = stubbed.get(i);
                    sw.write("0x");
                    sw.write(hex8(st.addr));
                    sw.write(' ');
                    sw.write(st.reason);
                    sw.write('\n');
                }
            }
        }

        return new Result(emitted.size(), sortedKnown.size(), stubbed);
    }

    private static void flushIfLarge(Writer w, StringBuilder buf) throws IOException {
        if (buf.length() >= 8192) {
            w.write(buf.toString());
            buf.setLength(0);
        }
    }

    private static void emitFunction(
            Elf elf,
            long start,
            List<Range> ranges,
            Set<Long> known,
            Set<Long> hooks,
            Map<Long, Patch> patches,
            TreeSet<Long> insns,
            Set<Long> labels,
            Set<Long> seen,
            Set<Long> consumed,
            Deque<Long> stack,
            Effect eff,
            StringBuilder out) {
        functionFlow(elf, start, ranges, known, insns, labels, seen, stack);
        consumed.clear();

        out.append("void f_");
        appendHex8(out, start);
        out.append("(CpuState *s) {\n");
        out.append("    SR_YIELD(s);\n");
        if (hooks.contains(start)) {
            out.append("    if (sr_func_hook(s, 0x");
            appendHex8(out, start);
            out.append("u)) return;\n");
        }
        if (!insns.isEmpty() && start != insns.first()) {
            labels.add(start);
            out.append("    goto L_");
            appendHex8(out, start);
            out.append(";\n");
        }

        for (Long addrObj : insns) {
            long addr = addrObj;
            if (consumed.contains(addr)) {
                if (labels.contains(addr)) {
                    long w = read32(elf, addr);
                    out.append("    goto L_ds_");
                    appendHex8(out, addr);
                    out.append(";\n");
                    out.append("  L_");
                    appendHex8(out, addr);
                    out.append(": ;\n");
                    if (w >= 0L) {
                        appendNormalLine(out, addr, w, patches, eff);
                        out.append('\n');
                    }
                    out.append("  L_ds_");
                    appendHex8(out, addr);
                    out.append(": ;\n");
                }
                continue;
            }
            if (labels.contains(addr)) {
                out.append("  L_");
                appendHex8(out, addr);
                out.append(": ;\n");
            }
            long w = read32(elf, addr);
            if (w < 0L) {
                continue;
            }
            int op = (int) (w >> 26);
            int fn = (int) (w & 0x3FL);

            if (!isControl(w)) {
                appendNormalLine(out, addr, w, patches, eff);
                out.append('\n');
                continue;
            }

            long ds = (addr + 4L) & 0xFFFFFFFFL;
            long dsw = read32(elf, ds);
            consumed.add(ds);
            boolean dsIsSyscall = dsw >= 0L && (dsw >> 26) == 0L && (dsw & 0x3FL) == 0x0CL;

            if (op == 3) { // jal
                long target = jumpTarget(addr, w);
                out.append("    sr_begin(s, 0x");
                appendHex8(out, addr);
                out.append("u, 0x");
                appendHex8(out, w);
                out.append("u); s->r[31] = 0x");
                appendHex8(out, (addr + 8L) & 0xFFFFFFFFL);
                out.append("u; sr_end(s, 0u, 0);\n");
                appendNormalLine(out, ds, dsw, patches, eff);
                out.append('\n');
                if (known.contains(target)) {
                    out.append("    f_");
                    appendHex8(out, target);
                    out.append("(s);\n");
                } else {
                    out.append("    dispatch(s, 0x");
                    appendHex8(out, target);
                    out.append("u);\n");
                }
                continue;
            }
            if (op == 0 && fn == 0x09) { // jalr rd, rs
                int d = rd(w);
                int a = rs(w);
                out.append("    sr_begin(s, 0x");
                appendHex8(out, addr);
                out.append("u, 0x");
                appendHex8(out, w);
                out.append("u); ");
                if (d != 0) {
                    out.append("s->r[").append(d).append("] = 0x");
                    appendHex8(out, (addr + 8L) & 0xFFFFFFFFL);
                    out.append("u; ");
                }
                out.append("sr_end(s, 0u, 0);\n");
                appendNormalLine(out, ds, dsw, patches, eff);
                out.append('\n');
                out.append("    { uint32_t _t = ");
                appendR(out, a);
                out.append("; dispatch(s, _t); }\n");
                continue;
            }
            if (op == 0 && fn == 0x08) { // jr rs
                int a = rs(w);
                out.append("    sr_begin(s, 0x");
                appendHex8(out, addr);
                out.append("u, 0x");
                appendHex8(out, w);
                out.append("u); sr_end(s, 0u, 0);\n");
                if (dsIsSyscall) {
                    out.append("    sr_hle_call(s, 0x");
                    appendHexMin(out, (dsw >> 6) & 0xFFFFFL);
                    out.append("u); return;\n");
                } else {
                    appendNormalLine(out, ds, dsw, patches, eff);
                    out.append('\n');
                    if (a == 31) {
                        out.append("    return;\n");
                    } else {
                        out.append("    { uint32_t _t = ");
                        appendR(out, a);
                        out.append("; dispatch(s, _t); return; }\n");
                    }
                }
                continue;
            }
            if (op == 2) { // j
                long target = jumpTarget(addr, w);
                out.append("    sr_begin(s, 0x");
                appendHex8(out, addr);
                out.append("u, 0x");
                appendHex8(out, w);
                out.append("u); sr_end(s, 0u, 0);\n");
                appendNormalLine(out, ds, dsw, patches, eff);
                out.append('\n');
                if (known.contains(target)) {
                    out.append("    f_");
                    appendHex8(out, target);
                    out.append("(s); return;\n");
                } else {
                    out.append("    ");
                    if (target <= addr) {
                        out.append("SR_YIELD(s); ");
                    }
                    out.append("goto L_");
                    appendHex8(out, target);
                    out.append(";\n");
                }
                continue;
            }
            // conditional branch
            long target = branchTarget(addr, w);
            boolean backEdge = target <= addr;
            boolean link = isLink(w);
            out.append("    { uint32_t _c = ");
            appendCondExpr(out, w);
            out.append(";\n");
            out.append("      sr_begin(s, 0x");
            appendHex8(out, addr);
            out.append("u, 0x");
            appendHex8(out, w);
            out.append("u); ");
            if (link) {
                out.append("s->r[31] = 0x");
                appendHex8(out, (addr + 8L) & 0xFFFFFFFFL);
                out.append("u; ");
            }
            out.append("sr_end(s, 0u, 0);\n");
            if (isLikely(w)) {
                out.append("      if (_c) { ");
                appendNormalLineTrimmed(out, ds, dsw, patches, eff);
                out.append(' ');
                if (backEdge) {
                    out.append("SR_YIELD(s); ");
                }
                out.append("goto L_");
                appendHex8(out, target);
                out.append("; } }\n");
            } else {
                out.append("   ");
                appendNormalLine(out, ds, dsw, patches, eff);
                out.append('\n');
                out.append("      if (_c) { ");
                if (backEdge) {
                    out.append("SR_YIELD(s); ");
                }
                out.append("goto L_");
                appendHex8(out, target);
                out.append("; } }\n");
            }
        }

        out.append("}\n\n");
    }

    private static void functionFlow(
            Elf elf,
            long start,
            List<Range> ranges,
            Set<Long> known,
            TreeSet<Long> insns,
            Set<Long> labels,
            Set<Long> seen,
            Deque<Long> stack) {
        insns.clear();
        labels.clear();
        seen.clear();
        stack.clear();
        stack.push(start);

        while (!stack.isEmpty()) {
            long pc = stack.pop();
            while (inRanges(pc, ranges) && !seen.contains(pc)) {
                seen.add(pc);
                insns.add(pc);
                long w = read32(elf, pc);
                if (w < 0L) {
                    break;
                }
                int op = (int) (w >> 26);
                int fn = (int) (w & 0x3FL);
                if (op == 3 || (op == 0 && fn == 0x09)) { // jal / jalr
                    long ds = (pc + 4L) & 0xFFFFFFFFL;
                    insns.add(ds);
                    seen.add(ds);
                    pc = (pc + 8L) & 0xFFFFFFFFL;
                    continue;
                }
                if (op == 2) { // j
                    long t = jumpTarget(pc, w);
                    long ds = (pc + 4L) & 0xFFFFFFFFL;
                    insns.add(ds);
                    seen.add(ds);
                    if (!known.contains(t) && inRanges(t, ranges)) {
                        labels.add(t);
                        stack.push(t);
                    }
                    break;
                }
                if (op == 0 && fn == 0x08) { // jr
                    long ds = (pc + 4L) & 0xFFFFFFFFL;
                    insns.add(ds);
                    seen.add(ds);
                    break;
                }
                if (op == 0 && fn == 0x0C) { // syscall
                    break;
                }
                if (isCondBranch(w)) {
                    long t = branchTarget(pc, w);
                    labels.add(t);
                    if (inRanges(t, ranges)) {
                        stack.push(t);
                    }
                    long ds = (pc + 4L) & 0xFFFFFFFFL;
                    insns.add(ds);
                    seen.add(ds);
                    pc = (pc + 8L) & 0xFFFFFFFFL;
                    continue;
                }
                pc = (pc + 4L) & 0xFFFFFFFFL;
            }
        }
    }

    private static void appendNormalLine(
            StringBuilder out,
            long addr,
            long w,
            Map<Long, Patch> patches,
            Effect eff) {
        Patch p = patches.get(addr);
        if (p != null) {
            if (isControl(w) || isControl(p.word)) {
                throw new IllegalStateException("patch at 0x" + hex8(addr) + ": only plain instructions can be patched");
            }
            out.append("    if (sr_patch_on[").append(p.index).append("]) { ");
            appendPlainLine(out, addr, p.word, eff);
            out.append(" } else { ");
            appendPlainLine(out, addr, w, eff);
            out.append(" }");
            return;
        }
        out.append("    ");
        appendPlainLine(out, addr, w, eff);
    }

    private static void appendNormalLineTrimmed(
            StringBuilder out,
            long addr,
            long w,
            Map<Long, Patch> patches,
            Effect eff) {
        Patch p = patches.get(addr);
        if (p != null) {
            if (isControl(w) || isControl(p.word)) {
                throw new IllegalStateException("patch at 0x" + hex8(addr) + ": only plain instructions can be patched");
            }
            out.append("if (sr_patch_on[").append(p.index).append("]) { ");
            appendPlainLine(out, addr, p.word, eff);
            out.append(" } else { ");
            appendPlainLine(out, addr, w, eff);
            out.append(" }");
            return;
        }
        appendPlainLine(out, addr, w, eff);
    }

    private static void appendPlainLine(StringBuilder out, long addr, long w, Effect eff) {
        computeEffect(addr, w, eff);
        out.append("sr_begin(s, 0x");
        appendHex8(out, addr);
        out.append("u, 0x");
        appendHex8(out, w);
        out.append("u); ");
        out.append(eff.stmt);
        out.append(" sr_end(s, ");
        out.append(eff.storeAddr != null ? eff.storeAddr : "0u");
        out.append(", ");
        out.append(eff.storeSize);
        out.append(");");
    }

    private static void computeEffect(long addr, long w, Effect eff) {
        int op = (int) (w >> 26);
        if (op == 0) {
            int fn = funct(w);
            int a = rs(w);
            int b = rt(w);
            int d = rd(w);
            int sh = sa(w);
            switch (fn) {
                case 0x00: eff.set(wr(d, "(" + R(b) + " << " + sh + ")"), null, 0); return;
                case 0x02: eff.set(wr(d, "(" + R(b) + " >> " + sh + ")"), null, 0); return;
                case 0x03: eff.set(wr(d, "((uint32_t)((int32_t)" + R(b) + " >> " + sh + "))"), null, 0); return;
                case 0x04: eff.set(wr(d, "(" + R(b) + " << (" + R(a) + " & 31))"), null, 0); return;
                case 0x06: eff.set(wr(d, "(" + R(b) + " >> (" + R(a) + " & 31))"), null, 0); return;
                case 0x07: eff.set(wr(d, "((uint32_t)((int32_t)" + R(b) + " >> (" + R(a) + " & 31)))"), null, 0); return;
                case 0x0A: eff.set("if (" + R(b) + " == 0) " + wr(d, R(a)), null, 0); return;
                case 0x0B: eff.set("if (" + R(b) + " != 0) " + wr(d, R(a)), null, 0); return;
                case 0x0D: eff.set("/* break: continue (matches PPSSPP headless) */ (void)0;", null, 0); return;
                case 0x10: eff.set(wr(d, "s->hi"), null, 0); return;
                case 0x11: eff.set("s->hi = " + R(a) + ";", null, 0); return;
                case 0x12: eff.set(wr(d, "s->lo"), null, 0); return;
                case 0x13: eff.set("s->lo = " + R(a) + ";", null, 0); return;
                case 0x16: eff.set(wr(d, "(" + R(a) + " == 0 ? 32u : (uint32_t)__builtin_clz(" + R(a) + "))"), null, 0); return;
                case 0x17: eff.set(wr(d, "(" + R(a) + " == 0xFFFFFFFFu ? 32u : (uint32_t)__builtin_clz(~" + R(a) + "))"), null, 0); return;
                case 0x18: eff.set("{ int64_t _p = (int64_t)(int32_t)" + R(a) + " * (int64_t)(int32_t)" + R(b) + "; s->lo = (uint32_t)_p; s->hi = (uint32_t)(_p >> 32); }", null, 0); return;
                case 0x19: eff.set("{ uint64_t _p = (uint64_t)" + R(a) + " * (uint64_t)" + R(b) + "; s->lo = (uint32_t)_p; s->hi = (uint32_t)(_p >> 32); }", null, 0); return;
                case 0x1A: eff.set("{ int32_t _a=(int32_t)" + R(a) + ", _b=(int32_t)" + R(b) + "; if (_a==(int32_t)0x80000000 && _b==-1){s->lo=0x80000000u;s->hi=0xFFFFFFFFu;} else if (_b!=0){s->lo=(uint32_t)(_a/_b);s->hi=(uint32_t)(_a%_b);} else {s->lo=_a<0?1u:0xFFFFFFFFu;s->hi=(uint32_t)_a;} }", null, 0); return;
                case 0x1B: eff.set("{ uint32_t _a=" + R(a) + ",_b=" + R(b) + "; if(_b!=0){s->lo=_a/_b;s->hi=_a%_b;} else {s->lo=_a<=0xFFFFu?0xFFFFu:0xFFFFFFFFu;s->hi=_a;} }", null, 0); return;
                case 0x1C: eff.set("{ int64_t _acc=((int64_t)(int32_t)s->hi<<32)|(uint32_t)s->lo; _acc+=(int64_t)(int32_t)" + R(a) + "*(int64_t)(int32_t)" + R(b) + "; s->lo=(uint32_t)_acc; s->hi=(uint32_t)(_acc>>32);}", null, 0); return;
                case 0x1D: eff.set("{ uint64_t _acc=((uint64_t)s->hi<<32)|s->lo; _acc+=(uint64_t)" + R(a) + "*(uint64_t)" + R(b) + "; s->lo=(uint32_t)_acc; s->hi=(uint32_t)(_acc>>32);}", null, 0); return;
                case 0x20:
                case 0x21: eff.set(wr(d, "(" + R(a) + " + " + R(b) + ")"), null, 0); return;
                case 0x22:
                case 0x23: eff.set(wr(d, "(" + R(a) + " - " + R(b) + ")"), null, 0); return;
                case 0x24: eff.set(wr(d, "(" + R(a) + " & " + R(b) + ")"), null, 0); return;
                case 0x25: eff.set(wr(d, "(" + R(a) + " | " + R(b) + ")"), null, 0); return;
                case 0x26: eff.set(wr(d, "(" + R(a) + " ^ " + R(b) + ")"), null, 0); return;
                case 0x27: eff.set(wr(d, "(~(" + R(a) + " | " + R(b) + "))"), null, 0); return;
                case 0x2A: eff.set(wr(d, "((int32_t)" + R(a) + " < (int32_t)" + R(b) + " ? 1u : 0u)"), null, 0); return;
                case 0x2B: eff.set(wr(d, "(" + R(a) + " < " + R(b) + " ? 1u : 0u)"), null, 0); return;
                case 0x2C: eff.set(wr(d, "({int32_t _x=(int32_t)" + R(a) + ",_y=(int32_t)" + R(b) + "; (uint32_t)(_x>_y?_x:_y);})"), null, 0); return;
                case 0x2D: eff.set(wr(d, "({int32_t _x=(int32_t)" + R(a) + ",_y=(int32_t)" + R(b) + "; (uint32_t)(_x<_y?_x:_y);})"), null, 0); return;
                case 0x2E: eff.set("{ int64_t _acc=((int64_t)(int32_t)s->hi<<32)|(uint32_t)s->lo; _acc-=(int64_t)(int32_t)" + R(a) + "*(int64_t)(int32_t)" + R(b) + "; s->lo=(uint32_t)_acc; s->hi=(uint32_t)(_acc>>32);}", null, 0); return;
                case 0x2F: eff.set("{ uint64_t _acc=((uint64_t)s->hi<<32)|s->lo; _acc-=(uint64_t)" + R(a) + "*(uint64_t)" + R(b) + "; s->lo=(uint32_t)_acc; s->hi=(uint32_t)(_acc>>32);}", null, 0); return;
                default:
                    throw new UnsupportedException("SPECIAL funct 0x" + hex2(fn) + " at 0x" + hex8(addr));
            }
        }
        switch (op) {
            case 0x08:
            case 0x09:
                eff.set(wr(rt(w), "(" + R(rs(w)) + " + " + simm(w) + ")"), null, 0);
                return;
            case 0x0A:
                eff.set(wr(rt(w), "((int32_t)" + R(rs(w)) + " < (int32_t)" + simm(w) + " ? 1u : 0u)"), null, 0);
                return;
            case 0x0B:
                eff.set(wr(rt(w), "(" + R(rs(w)) + " < " + simm(w) + " ? 1u : 0u)"), null, 0);
                return;
            case 0x0C:
                eff.set(wr(rt(w), "(" + R(rs(w)) + " & " + zimm(w) + ")"), null, 0);
                return;
            case 0x0D:
                eff.set(wr(rt(w), "(" + R(rs(w)) + " | " + zimm(w) + ")"), null, 0);
                return;
            case 0x0E:
                eff.set(wr(rt(w), "(" + R(rs(w)) + " ^ " + zimm(w) + ")"), null, 0);
                return;
            case 0x0F:
                eff.set(wr(rt(w), "(" + zimm(w) + " << 16)"), null, 0);
                return;
            case 0x1F: {
                int fn = funct(w);
                if (fn == 0x00) {
                    int pos = sa(w);
                    int size = ((int) ((w >> 11) & 0x1FL)) + 1;
                    long mask = size >= 32 ? 0xFFFFFFFFL : ((1L << size) - 1L);
                    eff.set(wr(rt(w), "((" + R(rs(w)) + " >> " + pos + ") & 0x" + Long.toHexString(mask) + "u)"), null, 0);
                    return;
                }
                if (fn == 0x04) {
                    int pos = sa(w);
                    int msb = (int) ((w >> 11) & 0x1FL);
                    int size = msb - pos + 1;
                    long mask = ((size >= 32 ? 0xFFFFFFFFL : ((1L << size) - 1L)) << pos) & 0xFFFFFFFFL;
                    String mhex = "0x" + Long.toHexString(mask) + "u";
                    eff.set(wr(rt(w), "((" + R(rt(w)) + " & ~" + mhex + ") | ((" + R(rs(w)) + " << " + pos + ") & " + mhex + "))"), null, 0);
                    return;
                }
                if (fn == 0x20) {
                    int sub = sa(w);
                    if (sub == 0x02) {
                        eff.set(wr(rd(w), "(((" + R(rt(w)) + " & 0x00FF00FFu) << 8) | ((" + R(rt(w)) + " >> 8) & 0x00FF00FFu))"), null, 0);
                        return;
                    }
                    if (sub == 0x10) {
                        eff.set(wr(rd(w), "((uint32_t)(int32_t)(int8_t)" + R(rt(w)) + ")"), null, 0);
                        return;
                    }
                    if (sub == 0x18) {
                        eff.set(wr(rd(w), "((uint32_t)(int32_t)(int16_t)" + R(rt(w)) + ")"), null, 0);
                        return;
                    }
                    if (sub == 0x03) {
                        eff.set(wr(rd(w), "__builtin_bswap32(" + R(rt(w)) + ")"), null, 0);
                        return;
                    }
                    if (sub == 0x14) {
                        eff.set(wr(rd(w), "sr_bitrev(" + R(rt(w)) + ")"), null, 0);
                        return;
                    }
                }
                throw new UnsupportedException("SPECIAL3 funct 0x" + hex2(fn) + " at 0x" + hex8(addr));
            }
            case 0x20:
                eff.set(wr(rt(w), "((uint32_t)(int32_t)(int8_t)MEM_R8(" + R(rs(w)) + " + " + simm(w) + "))"), null, 0);
                return;
            case 0x21:
                eff.set(wr(rt(w), "((uint32_t)(int32_t)(int16_t)MEM_R16(" + R(rs(w)) + " + " + simm(w) + "))"), null, 0);
                return;
            case 0x23:
                eff.set(wr(rt(w), "MEM_R32(" + R(rs(w)) + " + " + simm(w) + ")"), null, 0);
                return;
            case 0x24:
                eff.set(wr(rt(w), "MEM_R8(" + R(rs(w)) + " + " + simm(w) + ")"), null, 0);
                return;
            case 0x25:
                eff.set(wr(rt(w), "MEM_R16(" + R(rs(w)) + " + " + simm(w) + ")"), null, 0);
                return;
            case 0x28: {
                String ea = R(rs(w)) + " + " + simm(w);
                eff.set("MEM_W8(" + ea + ", " + R(rt(w)) + ");", "(" + ea + ")", 1);
                return;
            }
            case 0x29: {
                String ea = R(rs(w)) + " + " + simm(w);
                eff.set("MEM_W16(" + ea + ", " + R(rt(w)) + ");", "(" + ea + ")", 2);
                return;
            }
            case 0x2B: {
                String ea = R(rs(w)) + " + " + simm(w);
                eff.set("MEM_W32(" + ea + ", " + R(rt(w)) + ");", "(" + ea + ")", 4);
                return;
            }
            case 0x22:
                eff.set(wr(rt(w), "sr_lwl(" + R(rt(w)) + ", " + R(rs(w)) + " + " + simm(w) + ")"), null, 0);
                return;
            case 0x26:
                eff.set(wr(rt(w), "sr_lwr(" + R(rt(w)) + ", " + R(rs(w)) + " + " + simm(w) + ")"), null, 0);
                return;
            case 0x2A: {
                String ea = R(rs(w)) + " + " + simm(w);
                eff.set("sr_swl(" + ea + ", " + R(rt(w)) + ");", "((" + ea + ") & ~3u)", 4);
                return;
            }
            case 0x2E: {
                String ea = R(rs(w)) + " + " + simm(w);
                eff.set("sr_swr(" + ea + ", " + R(rt(w)) + ");", "((" + ea + ") & ~3u)", 4);
                return;
            }
            case 0x31:
                eff.set("s->fi[" + rt(w) + "] = MEM_R32(" + R(rs(w)) + " + " + simm(w) + ");", null, 0);
                return;
            case 0x39: {
                String ea = R(rs(w)) + " + " + simm(w);
                eff.set("MEM_W32(" + ea + ", s->fi[" + rt(w) + "]);", "(" + ea + ")", 4);
                return;
            }
            case 0x11:
                fpuEffect(addr, w, eff);
                return;
            case 0x2F:
                eff.set("(void)0;", null, 0);
                return;
            case 0x3F:
                eff.set((w & 0xFFFF0000L) == 0xFFFF0000L ? "(void)0;" : EAT_TRIM, null, 0);
                return;
            case 0x36:
            case 0x3E:
            case 0x32:
            case 0x3A:
            case 0x12:
            case 0x18:
            case 0x19:
            case 0x1B:
            case 0x37:
            case 0x34:
            case 0x3C:
                if (vfpuExtSupported(w)) {
                    eff.set("sr_vfpu_ext(s, 0x" + hex8(w) + "u);", null, 0);
                } else {
                    vfpuEffect(addr, w, eff);
                }
                return;
            default:
                throw new UnsupportedException("opcode 0x" + hex2(op) + " at 0x" + hex8(addr));
        }
    }

    private static boolean vfpuExtSupported(long w) {
        int op = (int) (w >> 26);
        if (op == 0x34) {
            int jump = (int) ((w >> 21) & 0x1FL);
            int sub = (int) ((w >> 16) & 0x1FL);
            if (jump >= 16 && jump <= 20) {
                return true;
            }
            if (jump == 1 && (sub <= 3 || sub >= 24)) {
                return true;
            }
            if (jump == 2 && (sub == 6 || sub == 7)) {
                return true;
            }
        }
        if (op == 0x3C) {
            int sel = (int) ((w >> 21) & 0x1FL);
            if (sel >= 16 && sel <= 19) {
                return true;
            }
            if (sel == 28 && ((w >> 16) & 0xFL) == 0L) {
                return true;
            }
        }
        return false;
    }

    private static void fpuEffect(long addr, long w, Effect eff) {
        int fmt = rs(w);
        int ft = rt(w);
        int fs = rd(w);
        int fdv = sa(w);
        if (fmt == 0x00) {
            eff.set(wr(ft, "s->fi[" + fs + "]"), null, 0);
            return;
        }
        if (fmt == 0x02) {
            eff.set(wr(ft, "(" + fs + " == 31 ? s->fcr31 : (" + fs + " == 0 ? 0x00003351u : 0u))"), null, 0);
            return;
        }
        if (fmt == 0x04) {
            eff.set("s->fi[" + fs + "] = " + R(ft) + ";", null, 0);
            return;
        }
        if (fmt == 0x06) {
            eff.set("if (" + fs + " == 31) s->fcr31 = " + R(ft) + ";", null, 0);
            return;
        }
        if (fmt == 0x10) {
            int fn = funct(w);
            switch (fn) {
                case 0x00: eff.set(F(fdv) + " = " + F(fs) + " + " + F(ft) + ";", null, 0); return;
                case 0x01: eff.set(F(fdv) + " = " + F(fs) + " - " + F(ft) + ";", null, 0); return;
                case 0x02:
                    eff.set("{ float _a=" + F(fs) + ",_b=" + F(ft) + "; if((isinf(_a)&&_b==0.0f)||(isinf(_b)&&_a==0.0f)) s->fi[" + fdv + "]=0x7fc00000u; else " + F(fdv) + "=_a*_b; }", null, 0);
                    return;
                case 0x03: eff.set(F(fdv) + " = " + F(fs) + " / " + F(ft) + ";", null, 0); return;
                case 0x04: eff.set(F(fdv) + " = sqrtf(" + F(fs) + ");", null, 0); return;
                case 0x05: eff.set(F(fdv) + " = fabsf(" + F(fs) + ");", null, 0); return;
                case 0x06: eff.set(F(fdv) + " = " + F(fs) + ";", null, 0); return;
                case 0x07: eff.set(F(fdv) + " = -" + F(fs) + ";", null, 0); return;
                case 0x0C:
                case 0x0D:
                case 0x0E:
                case 0x0F:
                case 0x24:
                    eff.set("s->fi[" + fdv + "] = sr_to_w(" + F(fs) + ", 0x" + hex2(fn) + ");", null, 0);
                    return;
                default:
                    if (fn >= 0x30) {
                        int cond = fn & 0xF;
                        eff.set("{ float _a=" + F(fs) + ",_b=" + F(ft)
                                + "; int _u=isnan(_a)||isnan(_b); int _l=!_u&&_a<_b; int _e=!_u&&_a==_b; "
                                + "s->fpcond = ((_u&&(" + cond + "&1))||(_e&&(" + cond + "&2))||(_l&&(" + cond + "&4)))?1u:0u; }", null, 0);
                        return;
                    }
                    break;
            }
        }
        if (fmt == 0x14 && funct(w) == 0x20) {
            eff.set(F(fdv) + " = (float)(int32_t)s->fi[" + fs + "];", null, 0);
            return;
        }
        throw new UnsupportedException("COP1 fmt 0x" + hex2(fmt) + " funct 0x" + hex2(funct(w)) + " at 0x" + hex8(addr));
    }

    private static void vfpuEffect(long addr, long w, Effect eff) {
        int op = (int) (w >> 26);
        if (op == 0x37) {
            int regnum = (int) ((w >> 24) & 3L);
            if (regnum == 3) {
                int vt = (int) ((w >> 16) & 0x7FL);
                int imm = (int) (w & 0xFFFFL);
                long bits;
                if (((w >> 23) & 1L) != 0L) {
                    bits = halfToF32Bits(imm);
                } else {
                    int iv = (imm & 0x8000) != 0 ? (imm - 0x10000) : imm;
                    bits = Float.floatToRawIntBits((float) iv) & 0xFFFFFFFFL;
                }
                int i0 = vregIndices(vt, 1)[0];
                String body = "uint32_t _bits=0x" + hex8(bits) + "u; float _d[1]; memcpy(_d,&_bits,4); "
                        + "sr_vwrite(s," + arr(new int[]{i0}) + ",_d,1,s->vfpuCtrl[2]);" + EAT;
                eff.set("{ " + body + " }", null, 0);
                return;
            }
            long data = w & 0xFFFFFL;
            if (regnum == 2) {
                data &= 0xFFFL;
            }
            eff.set("s->vfpuCtrl[" + regnum + "] = 0x" + Long.toHexString(data) + "u;", null, 0);
            return;
        }

        if (op == 0x34) {
            int vd = (int) (w & 0x7FL);
            int vs = (int) ((w >> 8) & 0x7FL);
            int n = vecSize(w);
            int jump = (int) ((w >> 21) & 0x1FL);
            int[] di = vregIndices(vd, n);
            if (jump == 0x15) {
                int tf = (int) ((w >> 19) & 1L);
                int imm3 = (int) ((w >> 16) & 7L);
                int[] si = vregIndices(vs, n);
                String rdSt = "float _s[4],_d[4]; sr_vread(_s,s," + arr(si) + "," + n + ",s->vfpuCtrl[0]); "
                        + "sr_vread(_d,s," + arr(di) + "," + n + ",s->vfpuCtrl[1]); ";
                String move;
                if (imm3 < 6) {
                    move = "if (((s->vfpuCtrl[3] >> " + imm3 + ") & 1u) == " + (1 - tf) + "u) "
                            + "{ for(int _i=0;_i<" + n + ";_i++) _d[_i]=_s[_i]; } ";
                } else if (imm3 == 6) {
                    move = "for(int _i=0;_i<" + n + ";_i++) "
                            + "if (((s->vfpuCtrl[3] >> _i) & 1u) == " + (1 - tf) + "u) _d[_i]=_s[_i]; ";
                } else {
                    throw new UnsupportedException("vcmov imm3 " + imm3 + " at 0x" + hex8(addr));
                }
                String body = rdSt + move + "sr_vwrite(s," + arr(di) + ",_d," + n + ",s->vfpuCtrl[2]);" + EAT;
                eff.set("{ " + body + " }", null, 0);
                return;
            }
            if (jump == 0x02) {
                int op9 = (int) ((w >> 16) & 0x1FL);
                if (op9 == 4) {
                    int[] si = vregIndices(vs, n);
                    String body = "float _s[4],_t[4],_d[4]; "
                            + "sr_vread(_s,s," + arr(si) + "," + n + ",s->vfpuCtrl[0]|0xF0000u); "
                            + "sr_vread(_t,s," + arr(si) + "," + n + ",(s->vfpuCtrl[1]&~0xFFu)|0x55u|0xF000u); "
                            + "for(int _i=0;_i<" + n + ";_i++) _d[_i]=isnan(_s[_i])?fabsf(_s[_i]):_t[_i]+_s[_i]; "
                            + "sr_vwrite(s," + arr(di) + ",_d," + n + ",s->vfpuCtrl[2]);" + EAT;
                    eff.set("{ " + body + " }", null, 0);
                    return;
                }
                throw new UnsupportedException("VFPU9 op 0x" + hex2(op9) + " at 0x" + hex8(addr));
            }
            if (jump == 0x03) {
                String val = VFPU_CST_LITS[(int) ((w >> 16) & 0x1FL)];
                String body = "float _d[4]; for(int _i=0;_i<" + n + ";_i++) _d[_i]=" + val + "; "
                        + "sr_vwrite(s," + arr(di) + ",_d," + n + ",s->vfpuCtrl[2]);" + EAT;
                eff.set("{ " + body + " }", null, 0);
                return;
            }
            if (jump != 0) {
                throw new UnsupportedException("VFPU4 jump 0x" + hex2(jump) + " at 0x" + hex8(addr));
            }
            int optype = (int) ((w >> 16) & 0x1FL);
            if (optype == 0 || optype == 1 || optype == 2 || optype == 4 || optype == 5) {
                int[] si = vregIndices(vs, n);
                String per;
                switch (optype) {
                    case 0: per = "_s[_i]"; break;
                    case 1: per = "fabsf(_s[_i])"; break;
                    case 2: per = "-_s[_i]"; break;
                    case 4: per = "(_s[_i]<=0.0f?0.0f:(_s[_i]>1.0f?1.0f:_s[_i]))"; break;
                    default: per = "(_s[_i]<-1.0f?-1.0f:(_s[_i]>1.0f?1.0f:_s[_i]))"; break;
                }
                String body = "float _s[4],_d[4]; sr_vread(_s,s," + arr(si) + "," + n + ",s->vfpuCtrl[0]); "
                        + "for(int _i=0;_i<" + n + ";_i++) _d[_i]=" + per + "; "
                        + "sr_vwrite(s," + arr(di) + ",_d," + n + ",s->vfpuCtrl[2]);" + EAT;
                eff.set("{ " + body + " }", null, 0);
                return;
            }
            String trans = transExpr(optype);
            if (trans != null) {
                int[] si = vregIndices(vs, n);
                String body = "float _s[4],_d[4]; sr_vread(_s,s," + arr(si) + "," + n + ",s->vfpuCtrl[0]); "
                        + "for(int _i=0;_i<" + n + ";_i++) _d[_i]=" + trans + "; "
                        + "sr_vwrite(s," + arr(di) + ",_d," + n + ",s->vfpuCtrl[2]);" + EAT;
                eff.set("{ " + body + " }", null, 0);
                return;
            }
            if (optype == 6 || optype == 7) {
                String val = (optype == 6) ? "0.0f" : "1.0f";
                String body = "float _d[4]; for(int _i=0;_i<" + n + ";_i++) _d[_i]=" + val + "; "
                        + "sr_vwrite(s," + arr(di) + ",_d," + n + ",s->vfpuCtrl[2]);" + EAT;
                eff.set("{ " + body + " }", null, 0);
                return;
            }
            if (optype == 3) {
                int offmask = n >= 3 ? 3 : 1;
                int off = vd & offmask;
                StringBuilder vals = new StringBuilder();
                for (int i = 0; i < n; i++) {
                    if (i > 0) vals.append(',');
                    vals.append(i == off ? "1.0f" : "0.0f");
                }
                String body = "float _d[4]={" + vals + "}; sr_vwrite(s," + arr(di) + ",_d," + n + ",s->vfpuCtrl[2]);" + EAT;
                eff.set("{ " + body + " }", null, 0);
                return;
            }
            throw new UnsupportedException("VV2Op optype " + optype + " at 0x" + hex8(addr));
        }

        if (op == 0x36 || op == 0x3E) {
            int vt = (int) (((w >> 16) & 0x1FL) | ((w & 1L) << 5));
            int[] idx = vregIndices(vt, 4);
            String base = "(" + R(rs(w)) + " + " + simm(w) + ")";
            StringBuilder parts = new StringBuilder();
            if (op == 0x36) {
                for (int i = 0; i < 4; i++) {
                    if (i > 0) parts.append(' ');
                    parts.append("s->vi[").append(idx[i]).append("] = MEM_R32(_a + ").append(i * 4).append(");");
                }
                eff.set("{ uint32_t _a = " + base + "; " + parts + " }", null, 0);
            } else {
                for (int i = 0; i < 4; i++) {
                    if (i > 0) parts.append(' ');
                    parts.append("MEM_W32(_a + ").append(i * 4).append(", s->vi[").append(idx[i]).append("]);");
                }
                eff.set("{ uint32_t _a = " + base + "; " + parts + " }", base, 16);
            }
            return;
        }

        if (op == 0x32 || op == 0x3A) {
            int vt = (int) (((w >> 16) & 0x1FL) | ((w & 3L) << 5));
            int i0 = vregIndices(vt, 1)[0];
            int off = (int) (w & 0xFFFCL);
            if ((off & 0x8000) != 0) {
                off -= 0x10000;
            }
            String addrE = "(" + R(rs(w)) + " + " + off + ")";
            if (op == 0x32) {
                eff.set("s->vi[" + i0 + "] = MEM_R32(" + addrE + ");", null, 0);
            } else {
                eff.set("MEM_W32(" + addrE + ", s->vi[" + i0 + "]);", addrE, 4);
            }
            return;
        }

        if (op == 0x12) {
            int sub = (int) ((w >> 21) & 0x1FL);
            int imm = (int) (w & 0xFFL);
            String regExpr;
            if (imm < 128) {
                int vidx = vregIndices(imm, 1)[0];
                regExpr = "s->vi[" + vidx + "]";
            } else {
                regExpr = "s->vfpuCtrl[" + (imm - 128) + "]";
            }
            if (sub == 3) {
                eff.set(wr(rt(w), regExpr), null, 0);
                return;
            }
            if (sub == 7) {
                eff.set(regExpr + " = " + R(rt(w)) + ";", null, 0);
                return;
            }
            throw new UnsupportedException("cop2 sub " + sub + " at 0x" + hex8(addr));
        }

        int vd = (int) (w & 0x7FL);
        int vs = (int) ((w >> 8) & 0x7FL);
        int vt = (int) ((w >> 16) & 0x7FL);
        int n = vecSize(w);
        int sub = (int) ((w >> 23) & 7L);
        int[] di = vregIndices(vd, n);
        int[] si = vregIndices(vs, n);

        if (op == 0x1B) {
            int[] ti = vregIndices(vt, n);
            if (sub == 0) {
                int cond = (int) (w & 0xFL);
                String cExpr = vcmpCond(cond);
                String body = "float _a[4],_b[4]; sr_vread(_a,s," + arr(si) + "," + n + ",s->vfpuCtrl[0]); "
                        + "sr_vread(_b,s," + arr(ti) + "," + n + ",s->vfpuCtrl[1]); "
                        + "int _cc=0,_or=0,_and=1,_aff=(1<<4)|(1<<5); "
                        + "for(int _i=0;_i<" + n + ";_i++){ float _x=_a[_i],_y=_b[_i]; int _c=(" + cExpr + "); "
                        + "_cc|=(_c<<_i);_or|=_c;_and&=_c;_aff|=1<<_i; } "
                        + "s->vfpuCtrl[3]=(s->vfpuCtrl[3]&~_aff)|((_cc|(_or<<4)|(_and<<5))&_aff);" + EAT;
                eff.set("{ " + body + " }", null, 0);
                return;
            }
            if (sub == 2 || sub == 3) {
                String ismin = (sub == 2) ? "1" : "0";
                String body = "float _a[4],_b[4],_d[4]; sr_vread(_a,s," + arr(si) + "," + n + ",s->vfpuCtrl[0]); "
                        + "sr_vread(_b,s," + arr(ti) + "," + n + ",s->vfpuCtrl[1]); "
                        + "for(int _i=0;_i<" + n + ";_i++){ int _an=isnan(_a[_i])||isinf(_a[_i]),_bn=isnan(_b[_i])||isinf(_b[_i]); "
                        + "if(_an||_bn){ int32_t _ai,_bi,_r; memcpy(&_ai,&_a[_i],4); memcpy(&_bi,&_b[_i],4); "
                        + "if(" + ismin + ") _r=(_ai<0&&_bi<0)?(_bi<_ai?_ai:_bi):(_ai<_bi?_ai:_bi); "
                        + "else _r=(_ai<0&&_bi<0)?(_ai<_bi?_ai:_bi):(_bi<_ai?_ai:_bi); memcpy(&_d[_i],&_r,4); } "
                        + "else _d[_i]=" + ismin + "?(_a[_i]<_b[_i]?_a[_i]:_b[_i]):(_b[_i]<_a[_i]?_a[_i]:_b[_i]); } "
                        + "sr_vwrite(s," + arr(di) + ",_d," + n + ",s->vfpuCtrl[2]);" + EAT;
                eff.set("{ " + body + " }", null, 0);
                return;
            }
            throw new UnsupportedException("VFPU3 sub " + sub + " at 0x" + hex8(addr));
        }

        if (op == 0x3C && sub == 7 && ((w >> 21) & 0x1FL) == 28L) {
            int which = (int) ((w >> 16) & 0xFL);
            if (which == 3 || which == 6 || which == 7) {
                int side = n;
                StringBuilder writes = new StringBuilder();
                for (int j = 0; j < side; j++) {
                    for (int i = 0; i < side; i++) {
                        String val;
                        if (which == 3) {
                            val = (i == j) ? "1.0f" : "0.0f";
                        } else if (which == 6) {
                            val = "0.0f";
                        } else {
                            val = "1.0f";
                        }
                        if (writes.length() > 0) writes.append(' ');
                        writes.append("s->v[").append(mregIndex(vd, side, j, i)).append("]=").append(val).append(';');
                    }
                }
                eff.set("{ " + writes + EAT + " }", null, 0);
                return;
            }
            throw new UnsupportedException("VFPUMatrix1 which " + which + " at 0x" + hex8(addr));
        }

        if (op == 0x3C && sub == 5) {
            int[] ti = vregIndices(vt, n);
            if (n == 4) {
                String body = "float _s[4],_t[4],_d[4]; sr_vread(_s,s," + arr(si) + ",4,s->vfpuCtrl[0]); "
                        + "sr_vread(_t,s," + arr(ti) + ",4,s->vfpuCtrl[1]); "
                        + "_d[0]=_s[0]*_t[3]+_s[1]*_t[2]-_s[2]*_t[1]+_s[3]*_t[0]; "
                        + "_d[1]=-_s[0]*_t[2]+_s[1]*_t[3]+_s[2]*_t[0]+_s[3]*_t[1]; "
                        + "_d[2]=_s[0]*_t[1]-_s[1]*_t[0]+_s[2]*_t[3]+_s[3]*_t[2]; "
                        + "_d[3]=-_s[0]*_t[0]-_s[1]*_t[1]-_s[2]*_t[2]+_s[3]*_t[3]; "
                        + "sr_vwrite(s," + arr(di) + ",_d,4,s->vfpuCtrl[2]);" + EAT;
                eff.set("{ " + body + " }", null, 0);
                return;
            }
            if (n == 3) {
                String body = "float _s[4],_t[4],_d[4]; sr_vread(_s,s," + arr(si) + ",3,s->vfpuCtrl[0]); "
                        + "sr_vread(_t,s," + arr(ti) + ",3,s->vfpuCtrl[1]); "
                        + "_d[0]=_s[1]*_t[2]-_s[2]*_t[1]; _d[1]=_s[2]*_t[0]-_s[0]*_t[2]; _d[2]=_s[0]*_t[1]-_s[1]*_t[0]; "
                        + "sr_vwrite(s," + arr(di) + ",_d,3,s->vfpuCtrl[2]);" + EAT;
                eff.set("{ " + body + " }", null, 0);
                return;
            }
            throw new UnsupportedException("vcrsp/vqmul size " + n + " at 0x" + hex8(addr));
        }

        if (op == 0x3C && sub == 7 && ((w >> 21) & 0x1FL) == 29L) {
            int ang = vregIndices(vs, 1)[0];
            int imm = (int) ((w >> 16) & 0x1FL);
            String neg = ((imm & 0x10) != 0) ? "-" : "";
            int sineLane = (imm >> 2) & 3;
            int cosLane = imm & 3;
            StringBuilder lines = new StringBuilder();
            lines.append("float _a=s->v[").append(ang).append("]; float _si=").append(neg)
                    .append("sr_vfpu_sin(_a),_co=sr_vfpu_cos(_a); float _d[4]={0,0,0,0};");
            if (sineLane == cosLane) {
                for (int i = 0; i < n; i++) {
                    lines.append(" _d[").append(i).append("]=_si;");
                }
                lines.append(" _d[").append(cosLane).append("]=_co;");
            } else {
                lines.append(" _d[").append(sineLane).append("]=_si; _d[").append(cosLane).append("]=_co;");
            }
            lines.append(" sr_vwrite(s,").append(arr(di)).append(",_d,").append(n).append(",s->vfpuCtrl[2]);").append(EAT);
            eff.set("{ " + lines + " }", null, 0);
            return;
        }

        if ((op == 0x18 && (sub == 0 || sub == 1 || sub == 7)) || (op == 0x19 && sub == 0)) {
            int[] ti = vregIndices(vt, n);
            char oper;
            if (op == 0x18) {
                oper = (sub == 0) ? '+' : (sub == 1 ? '-' : '/');
            } else {
                oper = '*';
            }
            String body = "float _s[4],_t[4],_d[4]; "
                    + "sr_vread(_s,s," + arr(si) + "," + n + ",s->vfpuCtrl[0]); "
                    + "sr_vread(_t,s," + arr(ti) + "," + n + ",s->vfpuCtrl[1]); "
                    + "for(int _i=0;_i<" + n + ";_i++) _d[_i]=_s[_i]" + oper + "_t[_i]; "
                    + "sr_vwrite(s," + arr(di) + ",_d," + n + ",s->vfpuCtrl[2]);" + EAT;
            eff.set("{ " + body + " }", null, 0);
            return;
        }

        if (op == 0x19 && sub == 1) {
            int[] ti = vregIndices(vt, n);
            int dst = vregIndices(vd, 1)[0];
            String body = "float _s[4],_t[4]; sr_vread(_s,s," + arr(si) + "," + n + ",s->vfpuCtrl[0]); "
                    + "sr_vread(_t,s," + arr(ti) + "," + n + ",s->vfpuCtrl[1]); "
                    + "float _d=0.0f; for(int _i=0;_i<" + n + ";_i++) _d+=_s[_i]*_t[_i]; "
                    + "float _dd[1]={_d}; sr_vwrite(s," + arr(new int[]{dst}) + ",_dd,1,s->vfpuCtrl[2]);" + EAT;
            eff.set("{ " + body + " }", null, 0);
            return;
        }

        if (op == 0x19 && sub == 4) {
            int[] ti = vregIndices(vt, n);
            int dst = vregIndices(vd, 1)[0];
            StringBuilder terms = new StringBuilder();
            for (int i = 0; i < n - 1; i++) {
                if (i > 0) terms.append('+');
                terms.append("_s[").append(i).append("]*_t[").append(i).append(']');
            }
            terms.append("+1.0f*_t[").append(n - 1).append(']');
            String body = "float _s[4],_t[4]; sr_vread(_s,s," + arr(si) + "," + n + ",s->vfpuCtrl[0]); "
                    + "sr_vread(_t,s," + arr(ti) + "," + n + ",s->vfpuCtrl[1]); "
                    + "float _d=" + terms + "; _d=isnan(_d)?fabsf(_d):_d; "
                    + "float _dd[1]={_d}; sr_vwrite(s," + arr(new int[]{dst}) + ",_dd,1,s->vfpuCtrl[2]);" + EAT;
            eff.set("{ " + body + " }", null, 0);
            return;
        }

        if (op == 0x19 && sub == 5) {
            int[] ti = vregIndices(vt, n);
            int[] ss = {1, 2, 0, 3};
            int[] ts = {2, 0, 1, 3};
            StringBuilder muls = new StringBuilder();
            for (int i = 0; i < n; i++) {
                if (i > 0) muls.append(' ');
                muls.append("_d[").append(i).append("]=_s[").append(ss[i]).append("]*_t[").append(ts[i]).append("];");
            }
            String body = "float _s[4],_t[4],_d[4]; sr_vread(_s,s," + arr(si) + "," + n + ",s->vfpuCtrl[0]); "
                    + "sr_vread(_t,s," + arr(ti) + "," + n + ",s->vfpuCtrl[1]); " + muls + " "
                    + "sr_vwrite(s," + arr(di) + ",_d," + n + ",s->vfpuCtrl[2]);" + EAT;
            eff.set("{ " + body + " }", null, 0);
            return;
        }

        if (op == 0x3C && sub == 0) {
            int side = vecSize(w);
            StringBuilder lines = new StringBuilder();
            for (int a = 0; a < side; a++) {
                for (int b = 0; b < side; b++) {
                    if (lines.length() > 0) lines.append(' ');
                    lines.append("float _m").append(a).append('_').append(b).append("=0.0f+");
                    for (int c = 0; c < side; c++) {
                        if (c > 0) lines.append('+');
                        lines.append("s->v[").append(mregIndex(vs, side, b, c)).append("]*s->v[")
                                .append(mregIndex(vt, side, a, c)).append(']');
                    }
                    lines.append(';');
                }
            }
            StringBuilder writes = new StringBuilder();
            for (int a = 0; a < side; a++) {
                for (int b = 0; b < side; b++) {
                    if (writes.length() > 0) writes.append(' ');
                    writes.append("s->v[").append(mregIndex(vd, side, a, b)).append("]=_m")
                            .append(a).append('_').append(b).append(';');
                }
            }
            eff.set("{ " + lines + " " + writes + EAT + " }", null, 0);
            return;
        }

        if (op == 0x3C && (sub == 1 || sub == 2 || sub == 3)) {
            int ins = sub;
            int side = ins + 1;
            int tn = Math.min(n, ins + 1);
            int[] ti = vregIndices(vt, side);
            int[] diV = vregIndices(vd, side);
            StringBuilder lines = new StringBuilder();
            for (int i = 0; i < side; i++) {
                if (lines.length() > 0) lines.append(' ');
                lines.append("float _v").append(i).append("=0.0f+");
                boolean firstTerm = true;
                for (int k = 0; k < tn; k++) {
                    if (!firstTerm) lines.append('+');
                    firstTerm = false;
                    lines.append("s->v[").append(mregIndex(vs, side, i, k)).append("]*s->v[").append(ti[k]).append(']');
                }
                if (ins >= n) {
                    if (!firstTerm) lines.append('+');
                    lines.append("s->v[").append(mregIndex(vs, side, i, ins)).append(']');
                }
                lines.append(';');
            }
            StringBuilder writes = new StringBuilder();
            for (int i = 0; i < side; i++) {
                if (writes.length() > 0) writes.append(' ');
                writes.append("s->v[").append(diV[i]).append("]=_v").append(i).append(';');
            }
            eff.set("{ " + lines + " " + writes + EAT + " }", null, 0);
            return;
        }

        if (op == 0x19 && sub == 2) {
            int scalar = vregIndices(vt, 1)[0];
            String body = "float _s[4],_d[4]; sr_vread(_s,s," + arr(si) + "," + n + ",s->vfpuCtrl[0]); "
                    + "float _sc=s->v[" + scalar + "]; "
                    + "for(int _i=0;_i<" + n + ";_i++) _d[_i]=_s[_i]*_sc; "
                    + "sr_vwrite(s," + arr(di) + ",_d," + n + ",s->vfpuCtrl[2]);" + EAT;
            eff.set("{ " + body + " }", null, 0);
            return;
        }

        throw new UnsupportedException("VFPU opcode 0x" + hex2(op) + " sub 0x" + Integer.toHexString(sub) + " at 0x" + hex8(addr));
    }

    private static String transExpr(int optype) {
        switch (optype) {
            case 16: return "sr_vfpu_rcp(_s[_i])";
            case 17: return "sr_vfpu_rsqrt(_s[_i])";
            case 18: return "sr_vfpu_sin(_s[_i])";
            case 19: return "sr_vfpu_cos(_s[_i])";
            case 20: return "sr_vfpu_exp2(_s[_i])";
            case 22: return "sr_vfpu_sqrt(_s[_i])";
            case 24: return "-sr_vfpu_rcp(_s[_i])";
            case 26: return "-sr_vfpu_sin(_s[_i])";
            default: return null;
        }
    }

    private static String vcmpCond(int cond) {
        switch (cond) {
            case 0: return "0";
            case 1: return "_x==_y";
            case 2: return "_x<_y";
            case 3: return "_x<=_y";
            case 4: return "1";
            case 5: return "_x!=_y";
            case 6: return "_x>=_y";
            case 7: return "_x>_y";
            case 8: return "_x==0.0f";
            case 9: return "isnan(_x)";
            case 10: return "isinf(_x)";
            case 11: return "(isnan(_x)||isinf(_x))";
            case 12: return "_x!=0.0f";
            case 13: return "!isnan(_x)";
            case 14: return "!isinf(_x)";
            case 15: return "!(isnan(_x)||isinf(_x))";
            default: throw new IllegalArgumentException("vcmp cond " + cond);
        }
    }

    private static long halfToF32Bits(int h) {
        long s = (h >> 15) & 1;
        int e = (h >> 10) & 0x1F;
        int m = h & 0x3FF;
        if (e == 0) {
            if (m == 0) {
                return s << 31;
            }
            int e2 = 127 - 15 + 1;
            while ((m & 0x400) == 0) {
                m <<= 1;
                e2 -= 1;
            }
            return (s << 31) | ((long) e2 << 23) | ((long) (m & 0x3FF) << 13);
        }
        if (e == 31) {
            return (s << 31) | (0xFFL << 23) | ((long) m << 13);
        }
        return (s << 31) | ((long) (e - 15 + 127) << 23) | ((long) m << 13);
    }

    private static String arr(int[] idx) {
        StringBuilder sb = new StringBuilder(32);
        sb.append("(const uint8_t[]){");
        for (int i = 0; i < idx.length; i++) {
            if (i > 0) sb.append(',');
            sb.append(idx[i]);
        }
        sb.append('}');
        return sb.toString();
    }

    private static int[] vregIndices(int reg, int size) {
        int mtx = (reg >> 2) & 7;
        int col = reg & 3;
        int transpose = (reg >> 5) & 1;
        int row;
        int length;
        if (size == 1) {
            transpose = 0;
            row = (reg >> 5) & 3;
            length = 1;
        } else if (size == 2) {
            row = (reg >> 5) & 2;
            length = 2;
        } else if (size == 3) {
            row = (reg >> 6) & 1;
            length = 3;
        } else {
            row = (reg >> 5) & 2;
            length = 4;
        }
        int[] out = new int[length];
        for (int i = 0; i < length; i++) {
            if (transpose != 0) {
                out[i] = mtx * 16 + ((row + i) & 3) * 4 + col;
            } else {
                out[i] = mtx * 16 + col * 4 + ((row + i) & 3);
            }
        }
        return out;
    }

    private static int vecSize(long w) {
        return (int) ((((w >> 7) & 1L) | ((w >> 14) & 2L)) + 1L);
    }

    private static int mregIndex(int reg, int side, int j, int i) {
        int mtx = (reg >> 2) & 7;
        int col = reg & 3;
        int transpose = (reg >> 5) & 1;
        int row;
        if (side == 1) {
            transpose = 0;
            row = (reg >> 5) & 3;
        } else if (side == 3) {
            row = (reg >> 6) & 1;
        } else {
            row = (reg >> 5) & 2;
        }
        if (transpose != 0) {
            return mtx * 16 + ((row + i) & 3) * 4 + ((col + j) & 3);
        }
        return mtx * 16 + ((col + j) & 3) * 4 + ((row + i) & 3);
    }

    private static boolean isCondBranch(long w) {
        int op = (int) (w >> 26);
        return (op >= 4 && op <= 7) || (op >= 20 && op <= 23) || op == 1
                || (op == 0x11 && rs(w) == 8) || (op == 0x12 && rs(w) == 8);
    }

    private static void appendCondExpr(StringBuilder out, long w) {
        int op = (int) (w >> 26);
        switch (op) {
            case 4:
            case 20:
                out.append('('); appendR(out, rs(w)); out.append(" == "); appendR(out, rt(w)); out.append(')');
                return;
            case 5:
            case 21:
                out.append('('); appendR(out, rs(w)); out.append(" != "); appendR(out, rt(w)); out.append(')');
                return;
            case 6:
            case 22:
                out.append("((int32_t)"); appendR(out, rs(w)); out.append(" <= 0)");
                return;
            case 7:
            case 23:
                out.append("((int32_t)"); appendR(out, rs(w)); out.append(" > 0)");
                return;
            case 1: {
                int sub = rt(w);
                if (sub == 0 || sub == 2 || sub == 0x10) {
                    out.append("((int32_t)"); appendR(out, rs(w)); out.append(" < 0)");
                    return;
                }
                if (sub == 1 || sub == 3 || sub == 0x11) {
                    out.append("((int32_t)"); appendR(out, rs(w)); out.append(" >= 0)");
                    return;
                }
                break;
            }
            case 0x11:
                if (rs(w) == 8) {
                    long tf = (w >> 16) & 1L;
                    out.append("(s->fpcond ").append(tf != 0L ? "!=" : "==").append(" 0)");
                    return;
                }
                break;
            case 0x12:
                if (rs(w) == 8) {
                    int imm3 = (int) ((w >> 18) & 7L);
                    long tf = (w >> 16) & 1L;
                    out.append("(((s->vfpuCtrl[3] >> ").append(imm3).append(") & 1u) == ").append(tf).append("u)");
                    return;
                }
                break;
            default:
                break;
        }
        throw new UnsupportedException("branch op 0x" + hex2(op));
    }

    private static boolean isLikely(long w) {
        int op = (int) (w >> 26);
        int r = rt(w);
        return (op >= 20 && op <= 23)
                || (op == 1 && (r == 2 || r == 3))
                || ((op == 0x11 || op == 0x12) && rs(w) == 8 && ((w >> 17) & 1L) != 0L);
    }

    private static boolean isLink(long w) {
        int r = rt(w);
        return (w >> 26) == 1L && (r == 0x10 || r == 0x11);
    }

    private static long branchTarget(long addr, long w) {
        return (addr + 4L + ((long) s16(w) << 2)) & 0xFFFFFFFFL;
    }

    private static long jumpTarget(long addr, long w) {
        return ((addr & 0xF0000000L) | ((w & 0x03FFFFFFL) << 2)) & 0xFFFFFFFFL;
    }

    private static boolean isControl(long w) {
        int op = (int) (w >> 26);
        int fn = (int) (w & 0x3FL);
        return op == 2 || op == 3 || (op == 0 && (fn == 0x08 || fn == 0x09)) || isCondBranch(w);
    }

    private static long read32(Elf elf, long addr) {
        byte[] b = elf.readAtVaddr(addr, 4);
        if (b == null || b.length < 4) {
            return -1L;
        }
        return Elf.u32(b, 0);
    }

    private static boolean inRanges(long addr, List<Range> ranges) {
        for (int i = 0, n = ranges.size(); i < n; i++) {
            Range r = ranges.get(i);
            if (addr >= r.lo && addr < r.hi) {
                return true;
            }
        }
        return false;
    }

    private static int rs(long w) { return (int) ((w >> 21) & 0x1FL); }
    private static int rt(long w) { return (int) ((w >> 16) & 0x1FL); }
    private static int rd(long w) { return (int) ((w >> 11) & 0x1FL); }
    private static int sa(long w) { return (int) ((w >> 6) & 0x1FL); }
    private static int funct(long w) { return (int) (w & 0x3FL); }

    private static int s16(long w) {
        int imm = (int) (w & 0xFFFFL);
        return (imm & 0x8000) != 0 ? (imm - 0x10000) : imm;
    }

    private static String simm(long w) {
        long v = (long) s16(w) & 0xFFFFFFFFL;
        return "0x" + hex8(v) + "u";
    }

    private static String zimm(long w) {
        return "0x" + Long.toHexString(w & 0xFFFFL) + "u";
    }

    private static String R(int i) {
        return i == 0 ? "0u" : ("s->r[" + i + "]");
    }

    private static void appendR(StringBuilder sb, int i) {
        if (i == 0) {
            sb.append("0u");
        } else {
            sb.append("s->r[").append(i).append(']');
        }
    }

    private static String F(int i) {
        return "s->f[" + i + "]";
    }

    private static String wr(int i, String expr) {
        return i == 0 ? "(void)0;" : ("s->r[" + i + "] = " + expr + ";");
    }

    private static void appendHex8(StringBuilder sb, long v) {
        sb.append(HEX[(int) ((v >>> 28) & 0xFL)]);
        sb.append(HEX[(int) ((v >>> 24) & 0xFL)]);
        sb.append(HEX[(int) ((v >>> 20) & 0xFL)]);
        sb.append(HEX[(int) ((v >>> 16) & 0xFL)]);
        sb.append(HEX[(int) ((v >>> 12) & 0xFL)]);
        sb.append(HEX[(int) ((v >>> 8) & 0xFL)]);
        sb.append(HEX[(int) ((v >>> 4) & 0xFL)]);
        sb.append(HEX[(int) (v & 0xFL)]);
    }

    private static void appendHexMin(StringBuilder sb, long v) {
        long u = v & 0xFFFFFFFFL;
        if (u == 0L) {
            sb.append('0');
            return;
        }
        int shift = 28;
        while (shift > 0 && ((u >>> shift) & 0xFL) == 0L) {
            shift -= 4;
        }
        while (shift >= 0) {
            sb.append(HEX[(int) ((u >>> shift) & 0xFL)]);
            shift -= 4;
        }
    }

    private static String hex8(long v) {
        char[] c = new char[8];
        c[0] = HEX[(int) ((v >>> 28) & 0xFL)];
        c[1] = HEX[(int) ((v >>> 24) & 0xFL)];
        c[2] = HEX[(int) ((v >>> 20) & 0xFL)];
        c[3] = HEX[(int) ((v >>> 16) & 0xFL)];
        c[4] = HEX[(int) ((v >>> 12) & 0xFL)];
        c[5] = HEX[(int) ((v >>> 8) & 0xFL)];
        c[6] = HEX[(int) ((v >>> 4) & 0xFL)];
        c[7] = HEX[(int) (v & 0xFL)];
        return new String(c);
    }

    private static String hex2(int v) {
        return new String(new char[]{HEX[(v >>> 4) & 0xF], HEX[v & 0xF]});
    }

    private static long parseHex(String s) {
        String clean = (s.startsWith("0x") || s.startsWith("0X")) ? s.substring(2) : s;
        return Long.parseUnsignedLong(clean, 16) & 0xFFFFFFFFL;
    }

    private static String stripTomlComment(String line) {
        boolean inQuotes = false;
        boolean escaped = false;
        for (int i = 0, n = line.length(); i < n; i++) {
            char c = line.charAt(i);
            if (escaped) {
                escaped = false;
            } else if (c == '\\' && inQuotes) {
                escaped = true;
            } else if (c == '"') {
                inQuotes = !inQuotes;
            } else if (c == '#' && !inQuotes) {
                return line.substring(0, i);
            }
        }
        return line;
    }

    private static long parseTomlAddr(String val) {
        String s = unquoteTomlString(val).replace("_", "").trim();
        if (s.startsWith("0x") || s.startsWith("0X")) {
            return Long.parseUnsignedLong(s.substring(2), 16) & 0xFFFFFFFFL;
        }
        return Long.parseLong(s) & 0xFFFFFFFFL;
    }

    private static String unquoteTomlString(String raw) {
        if (raw.length() >= 2 && raw.startsWith("\"") && raw.endsWith("\"")) {
            return raw.substring(1, raw.length() - 1);
        }
        return raw;
    }
}
