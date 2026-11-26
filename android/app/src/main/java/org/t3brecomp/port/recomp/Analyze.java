package org.t3brecomp.port.recomp;

import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.Paths;
import java.util.ArrayDeque;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Collections;
import java.util.Deque;
import java.util.HashSet;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;
import java.util.Set;
import java.util.TreeSet;

/**
 * Function-boundary analyzer for PSP ELF/PRX modules, ported from {@code runtime/tools/analyze.py}.
 *
 * <p>Discovers function entry points without relying on a symbol table, and emits/loads the
 * round-trippable {@code functions.toml} inventory.
 */
public final class Analyze {
    public static final List<String> EXEC_SECTIONS = Collections.unmodifiableList(
            Arrays.asList(".text", ".init", ".fini", ".sceStub.text"));

    private static final List<String> EXPORT_AND_CTOR_SECTIONS = Arrays.asList(
            ".rodata.sceModuleInfo",
            ".lib.ent",
            ".rodata.sceResident",
            ".ctors",
            ".dtors",
            ".init_array",
            ".fini_array");

    private static final List<String> DATA_SECTIONS = Arrays.asList(".rodata", ".data", ".sdata");
    private static final List<String> FUNC_ORDER = Arrays.asList("addr", "kind", "name", "skip", "note");

    public static final class Range {
        public final long lo;
        public final long hi;

        public Range(long lo, long hi) {
            this.lo = lo;
            this.hi = hi;
        }

        public boolean contains(long addr) {
            return addr >= lo && addr < hi;
        }
    }

    public static final class AnalysisResult {
        public final Set<Long> functions;
        public final List<Range> ranges;

        public AnalysisResult(Set<Long> functions, List<Range> ranges) {
            this.functions = functions;
            this.ranges = ranges;
        }
    }

    public static final class FunctionEntry {
        public final Map<String, Object> fields;

        public FunctionEntry(Map<String, Object> fields) {
            this.fields = new LinkedHashMap<>(fields);
        }

        public long addr() {
            Object v = fields.get("addr");
            if (v instanceof Number) {
                return ((Number) v).longValue() & 0xFFFFFFFFL;
            }
            if (v instanceof String) {
                return parseAddrString((String) v);
            }
            return 0L;
        }

        public String kind() {
            Object v = fields.get("kind");
            return v != null ? String.valueOf(v) : null;
        }

        public String name() {
            Object v = fields.get("name");
            return v != null ? String.valueOf(v) : null;
        }

        public boolean skip() {
            Object v = fields.get("skip");
            return Boolean.TRUE.equals(v);
        }

        public String note() {
            Object v = fields.get("note");
            return v != null ? String.valueOf(v) : null;
        }
    }

    public static final class Model {
        public final String module;
        public final long entry;
        public final List<FunctionEntry> functions;

        public Model(String module, long entry, List<FunctionEntry> functions) {
            this.module = module;
            this.entry = entry & 0xFFFFFFFFL;
            this.functions = functions;
        }
    }

    private Analyze() {
    }

    public static byte[] sectionBytes(Elf elf, Elf.Section s) {
        return elf.sectionBytes(s);
    }

    public static List<Range> execRanges(Elf elf) {
        List<Range> ranges = new ArrayList<>();

        for (String name : EXEC_SECTIONS) {
            Elf.Section s = elf.sec(name);
            if (s != null && s.size != 0) {
                ranges.add(new Range(s.addr, s.addr + s.size));
            }
        }

        if (ranges.isEmpty()) {
            for (Elf.Section s : elf.sections) {
                if (s.size > 0 && (s.flags & Elf.SHF_EXECINSTR) != 0) {
                    ranges.add(new Range(s.addr, s.addr + s.size));
                }
            }
        }

        if (ranges.isEmpty()) {
            for (Elf.Segment seg : elf.segments) {
                if (seg.type == Elf.PT_LOAD && (seg.flags & Elf.PF_X) != 0) {
                    ranges.add(new Range(seg.vaddr, seg.vaddr + seg.memsz));
                }
            }
        }

        return ranges;
    }

    public static boolean inRanges(long addr, List<Range> ranges) {
        for (int i = 0, n = ranges.size(); i < n; i++) {
            Range r = ranges.get(i);
            if (addr >= r.lo && addr < r.hi) {
                return true;
            }
        }
        return false;
    }

    private static boolean inText(long a, Elf.Section text, List<Range> ranges) {
        if (text != null) {
            return a >= text.addr && a < text.addr + text.size && (a & 3L) == 0L;
        }
        return (a & 3L) == 0L && inRanges(a, ranges);
    }

    public static void traceFunction(
            Elf elf,
            long start,
            List<Range> ranges,
            Set<Long> covered,
            Set<Long> calls) {
        Deque<Long> stack = new ArrayDeque<>();
        stack.push(start);
        Set<Long> local = new HashSet<>();

        while (!stack.isEmpty()) {
            long pc = stack.pop();
            while (inRanges(pc, ranges) && !local.contains(pc)) {
                local.add(pc);
                covered.add(pc);
                byte[] wb = elf.readAtVaddr(pc, 4);
                if (wb == null || wb.length < 4) {
                    break;
                }
                long word = Elf.u32(wb, 0);
                int op = (int) (word >>> 26);
                int funct = (int) (word & 0x3FL);

                if (op == 3) {
                    long target = (pc & 0xF0000000L) | ((word & 0x03FFFFFFL) << 2);
                    if (inRanges(target, ranges)) {
                        calls.add(target);
                    }
                    covered.add(pc + 4L);
                    pc += 8L;
                    continue;
                }
                if (op == 2) {
                    long target = (pc & 0xF0000000L) | ((word & 0x03FFFFFFL) << 2);
                    covered.add(pc + 4L);
                    if (inRanges(target, ranges)) {
                        calls.add(target);
                    }
                    break;
                }
                if (op == 0 && funct == 0x08) {
                    covered.add(pc + 4L);
                    break;
                }

                boolean isBranch = isBranchOp(op, word);
                if (isBranch) {
                    int off = (int) (word & 0xFFFFL);
                    if ((off & 0x8000) != 0) {
                        off -= 0x10000;
                    }
                    long target = pc + 4L + ((long) off << 2);
                    if (inRanges(target, ranges)) {
                        stack.push(target);
                    }
                    covered.add(pc + 4L);
                    if (op == 4 && ((word >>> 21) & 0x1FL) == 0 && ((word >>> 16) & 0x1FL) == 0) {
                        break;
                    }
                    pc += 8L;
                    continue;
                }
                pc += 4L;
            }
        }
    }

    private static boolean isBranchOp(int op, long word) {
        if (op == 1 || (op >= 4 && op <= 7) || (op >= 20 && op <= 23)) {
            return true;
        }
        return (op == 0x11 || op == 0x12) && (((word >>> 21) & 0x1FL) == 8L);
    }

    public static AnalysisResult analyze(Elf elf) {
        List<Range> ranges = execRanges(elf);
        Elf.Section text = elf.sec(".text");

        Set<Long> hc = new HashSet<>();
        Path symPath = Paths.get("build/mygame/symbols.sym");
        if (Files.isRegularFile(symPath)) {
            try {
                for (String line : Files.readAllLines(symPath, StandardCharsets.UTF_8)) {
                    String trimmed = line.trim();
                    if (!trimmed.isEmpty()) {
                        String[] parts = trimmed.split("\\s+");
                        if (parts.length > 0) {
                            try {
                                long addr = Long.parseUnsignedLong(parts[0], 16);
                                if (inRanges(addr, ranges)) {
                                    hc.add(addr);
                                }
                            } catch (NumberFormatException ignored) {
                            }
                        }
                    }
                }
            } catch (IOException ignored) {
            }
        }
        if (inRanges(elf.entry, ranges)) {
            hc.add(elf.entry);
        }

        for (String nm : EXPORT_AND_CTOR_SECTIONS) {
            Elf.Section s = elf.sec(nm);
            if (s == null || s.type == Elf.SHT_NOBITS) {
                continue;
            }
            byte[] blob = sectionBytes(elf, s);
            for (int o = 0; o <= blob.length - 4; o += 4) {
                long val = Elf.u32(blob, o);
                if (inRanges(val, ranges)) {
                    hc.add(val);
                }
            }
        }

        List<Elf.Section> dataSecs = new ArrayList<>();
        boolean anyNamedData = false;
        for (String nm : DATA_SECTIONS) {
            Elf.Section s = elf.sec(nm);
            if (s != null) {
                anyNamedData = true;
                dataSecs.add(s);
            }
        }
        if (!anyNamedData) {
            for (Elf.Section s : elf.sections) {
                if (s.type == Elf.SHT_PROGBITS && s.size != 0 && s.addr != 0
                        && (s.flags & Elf.SHF_EXECINSTR) == 0 && (s.flags & Elf.SHF_ALLOC) != 0) {
                    dataSecs.add(s);
                }
            }
        }
        for (Elf.Section s : dataSecs) {
            if (s == null || s.type == Elf.SHT_NOBITS) {
                continue;
            }
            byte[] blob = sectionBytes(elf, s);
            for (int o = 0; o <= blob.length - 4; o += 4) {
                long val = Elf.u32(blob, o);
                if (inText(val, text, ranges)) {
                    hc.add(val);
                }
            }
        }

        TreeSet<Long> noisy = new TreeSet<>();
        for (Range r : ranges) {
            long span = r.hi - r.lo;
            if (span <= 0) {
                continue;
            }
            byte[] blob = elf.readAtVaddr(r.lo, (int) span);
            if (blob == null) {
                continue;
            }
            long[] hireg = new long[32];
            boolean[] hasHireg = new boolean[32];

            for (int off = 0; off <= blob.length - 4; off += 4) {
                long word = Elf.u32(blob, off);
                long addr = r.lo + off;
                int op = (int) (word >>> 26);

                if (op == 3) {
                    long target = (addr & 0xF0000000L) | ((word & 0x03FFFFFFL) << 2);
                    if (inRanges(target, ranges)) {
                        hc.add(target);
                    }
                } else if (op == 2) {
                    long target = (addr & 0xF0000000L) | ((word & 0x03FFFFFFL) << 2);
                    if (inRanges(target, ranges)) {
                        noisy.add(target);
                    }
                }

                if ((word >>> 16) == 0x27BDL && (word & 0x8000L) != 0) {
                    noisy.add(addr);
                }

                boolean isUncond = op == 2
                        || (op == 0 && (word & 0x3FL) == 0x08L)
                        || (op == 4 && ((word >>> 21) & 0x1FL) == 0L && ((word >>> 16) & 0x1FL) == 0L);
                if (isUncond && inRanges(addr + 8L, ranges)) {
                    noisy.add(addr + 8L);
                }

                if (op == 0x0F) {
                    int rt = (int) ((word >>> 16) & 0x1FL);
                    hireg[rt] = (word & 0xFFFFL) << 16;
                    hasHireg[rt] = true;
                } else if (op == 0x09) {
                    int rs = (int) ((word >>> 21) & 0x1FL);
                    if (hasHireg[rs]) {
                        long imm = word & 0xFFFFL;
                        long simm = (imm & 0x8000L) != 0 ? (imm - 0x10000L) : imm;
                        long val = (hireg[rs] + simm) & 0xFFFFFFFFL;
                        if (inText(val, text, ranges)) {
                            hc.add(val);
                        }
                    }
                } else if (op == 0x0D) {
                    int rs = (int) ((word >>> 21) & 0x1FL);
                    if (hasHireg[rs]) {
                        long val = hireg[rs] | (word & 0xFFFFL);
                        if (inText(val, text, ranges)) {
                            hc.add(val);
                        }
                    }
                }
            }
        }

        Set<Long> covered = new HashSet<>();
        Set<Long> calls = new HashSet<>();
        Set<Long> functions = new HashSet<>(hc);
        Deque<Long> work = new ArrayDeque<>(hc);

        while (!work.isEmpty()) {
            long s = work.pop();
            if (inRanges(s, ranges)) {
                traceFunction(elf, s, ranges, covered, calls);
            }
            List<Long> callSnap = new ArrayList<>(calls);
            for (int i = 0, n = callSnap.size(); i < n; i++) {
                long t = callSnap.get(i);
                if (!functions.contains(t) && inRanges(t, ranges)) {
                    functions.add(t);
                    work.push(t);
                }
            }
        }

        boolean changed = true;
        while (changed) {
            changed = false;
            for (Long cObj : noisy) {
                long c = cObj;
                if (inRanges(c, ranges) && !covered.contains(c) && !functions.contains(c)) {
                    functions.add(c);
                    traceFunction(elf, c, ranges, covered, calls);
                    List<Long> callSnap = new ArrayList<>(calls);
                    for (int i = 0, n = callSnap.size(); i < n; i++) {
                        long t = callSnap.get(i);
                        if (!functions.contains(t) && inRanges(t, ranges)) {
                            functions.add(t);
                            traceFunction(elf, t, ranges, covered, calls);
                        }
                    }
                    changed = true;
                }
            }
        }

        return new AnalysisResult(new TreeSet<>(functions), ranges);
    }

    public static Model buildModel(Elf elf, Set<Long> starts) {
        Elf.Section stub = elf.sec(".sceStub.text");
        List<Long> sortedStarts = new ArrayList<>(starts);
        Collections.sort(sortedStarts);

        List<FunctionEntry> functions = new ArrayList<>(sortedStarts.size());
        for (int i = 0, n = sortedStarts.size(); i < n; i++) {
            long a = sortedStarts.get(i);
            String kind = (stub != null && a >= stub.addr && a < stub.addr + stub.size)
                    ? "import_stub"
                    : "function";
            Map<String, Object> fields = new LinkedHashMap<>();
            fields.put("addr", a);
            fields.put("kind", kind);
            functions.add(new FunctionEntry(fields));
        }

        String module = elf.sec(".rodata.sceModuleInfo") != null ? "prx" : "elf";
        return new Model(module, elf.entry, functions);
    }

    private static String fmtValue(String key, Object val) {
        if ("addr".equals(key) || "entry".equals(key)) {
            long v = ((Number) val).longValue() & 0xFFFFFFFFL;
            return String.format("0x%08x", v);
        }
        if (val instanceof Boolean) {
            return ((Boolean) val) ? "true" : "false";
        }
        if (val instanceof Integer || val instanceof Long) {
            return String.valueOf(val);
        }
        String s = String.valueOf(val)
                .replace("\\", "\\\\")
                .replace("\"", "\\\"");
        return "\"" + s + "\"";
    }

    public static String toToml(Model model) {
        StringBuilder sb = new StringBuilder(model.functions.size() * 48 + 256);
        sb.append("# Function inventory emitted by tools/analyze.py. Machine-generated, human-editable.\n");
        sb.append("# Edit names/skip/note or add functions; the loader round-trips edits without loss.\n");
        sb.append("module = ").append(fmtValue("module", model.module)).append('\n');
        sb.append("entry = ").append(fmtValue("entry", model.entry)).append('\n');
        sb.append('\n');

        for (int i = 0, n = model.functions.size(); i < n; i++) {
            FunctionEntry fn = model.functions.get(i);
            sb.append("[[function]]\n");
            for (String k : FUNC_ORDER) {
                if (fn.fields.containsKey(k)) {
                    sb.append(k).append(" = ").append(fmtValue(k, fn.fields.get(k))).append('\n');
                }
            }
            for (Map.Entry<String, Object> e : fn.fields.entrySet()) {
                if (!FUNC_ORDER.contains(e.getKey())) {
                    sb.append(e.getKey()).append(" = ").append(fmtValue(e.getKey(), e.getValue())).append('\n');
                }
            }
            if (i + 1 < n) {
                sb.append('\n');
            }
        }
        return sb.toString();
    }

    public static void emitToml(Model model, Path outPath) throws IOException {
        Path parent = outPath.toAbsolutePath().getParent();
        if (parent != null) {
            Files.createDirectories(parent);
        }
        // Files.writeString needs Android 13 (API 33); the app runs from Android 10 (API 29)
        Files.write(outPath, toToml(model).getBytes(StandardCharsets.US_ASCII));
    }

    public static Model loadToml(Path path) throws IOException {
        List<String> lines = Files.readAllLines(path, StandardCharsets.UTF_8);
        String module = "elf";
        long entry = 0L;
        List<FunctionEntry> functions = new ArrayList<>();
        Map<String, Object> current = null;

        for (String rawLine : lines) {
            String line = stripTomlComment(rawLine).trim();
            if (line.isEmpty()) {
                continue;
            }
            if ("[[function]]".equals(line)) {
                if (current != null) {
                    functions.add(new FunctionEntry(current));
                }
                current = new LinkedHashMap<>();
                continue;
            }
            int eq = line.indexOf('=');
            if (eq <= 0) {
                continue;
            }
            String key = line.substring(0, eq).trim();
            String valStr = line.substring(eq + 1).trim();
            Object val = parseTomlValue(valStr);
            if (current == null) {
                if ("module".equals(key)) {
                    module = String.valueOf(val);
                } else if ("entry".equals(key) && val instanceof Number) {
                    entry = ((Number) val).longValue() & 0xFFFFFFFFL;
                }
            } else {
                current.put(key, val);
            }
        }
        if (current != null) {
            functions.add(new FunctionEntry(current));
        }
        return new Model(module, entry, functions);
    }

    private static String stripTomlComment(String line) {
        boolean inQuotes = false;
        boolean escaped = false;
        for (int i = 0; i < line.length(); i++) {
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

    private static Object parseTomlValue(String raw) {
        if (raw.startsWith("\"") && raw.endsWith("\"") && raw.length() >= 2) {
            StringBuilder sb = new StringBuilder(raw.length() - 2);
            boolean escaped = false;
            for (int i = 1; i < raw.length() - 1; i++) {
                char c = raw.charAt(i);
                if (escaped) {
                    if (c == 'n') {
                        sb.append('\n');
                    } else if (c == 't') {
                        sb.append('\t');
                    } else {
                        sb.append(c);
                    }
                    escaped = false;
                } else if (c == '\\') {
                    escaped = true;
                } else {
                    sb.append(c);
                }
            }
            return sb.toString();
        }
        if ("true".equals(raw)) {
            return Boolean.TRUE;
        }
        if ("false".equals(raw)) {
            return Boolean.FALSE;
        }
        String clean = raw.replace("_", "");
        if (clean.startsWith("0x") || clean.startsWith("0X")) {
            return Long.parseUnsignedLong(clean.substring(2), 16);
        }
        try {
            return Long.parseLong(clean);
        } catch (NumberFormatException e) {
            return raw;
        }
    }

    private static long parseAddrString(String s) {
        String valStr = s.trim();
        if (valStr.startsWith("0x") || valStr.startsWith("0X")) {
            return Long.parseUnsignedLong(valStr.substring(2), 16);
        }
        return Long.parseLong(valStr);
    }
}
