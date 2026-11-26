package org.t3brecomp.port.recomp;

import java.io.IOException;
import java.io.InterruptedIOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.Paths;
import java.util.HashSet;
import java.util.NavigableMap;
import java.util.Set;

/**
 * Command-line entry point for the Java recompilation pipeline.
 */
public final class RecompCli {
    public interface ProgressListener {
        void onProgress(float fraction, String stage);
    }

    public static final class AllResult {
        public final int emittedCount;
        public final int totalCount;
        public final int chunkCount;

        public AllResult(int emittedCount, int totalCount, int chunkCount) {
            this.emittedCount = emittedCount;
            this.totalCount = totalCount;
            this.chunkCount = chunkCount;
        }
    }

    private RecompCli() {
    }

    public static AllResult runAll(
            Path elfPath,
            long base,
            Path hooksPath,
            Path outDir,
            ProgressListener progress) throws IOException {
        return runAll(elfPath, base, hooksPath, outDir, progress, 4.0);
    }

    public static AllResult runAll(
            Path elfPath,
            long base,
            Path hooksPath,
            Path outDir,
            ProgressListener progress,
            double chunkMb) throws IOException {
        Files.createDirectories(outDir);
        report(progress, 0.00f, "image");

        Elf elf = new Elf(elfPath, base);
        if (elf.reloc != null) {
            elf.reloc.writeImage(outDir.resolve("image.bin"));
        } else {
            PrxLoad prx = new PrxLoad(new Elf(elfPath, null), base);
            prx.relocate();
            prx.writeImage(outDir.resolve("image.bin"));
        }
        checkCancelled();
        report(progress, 0.10f, "imports");

        NavigableMap<Long, Imports.ImportEntry> stubs = Imports.parseImports(elf);
        Imports.writeToml(stubs, outDir.resolve("imports.toml"));
        checkCancelled();
        report(progress, 0.18f, "analyze");

        Analyze.AnalysisResult analysis = Analyze.analyze(elf);
        Analyze.Model model = Analyze.buildModel(elf, analysis.functions);
        Analyze.emitToml(model, outDir.resolve("functions.toml"));
        checkCancelled();

        Set<Long> funcAddrs = new HashSet<>(model.functions.size() * 2);
        for (Analyze.FunctionEntry fn : model.functions) {
            if ("function".equals(fn.kind())) {
                funcAddrs.add(fn.addr());
            }
        }

        Codegen.HooksConfig hooksCfg = Codegen.parseHooksFile(hooksPath);
        Path recompPath = outDir.resolve("recomp.c");
        report(progress, 0.35f, "codegen");
        Codegen.Result cgRes;
        SplitRecomp.SplitResult spRes;
        try {
            cgRes = Codegen.generate(elf, funcAddrs, hooksCfg, recompPath,
                    progress == null ? null : (done, total) -> {
                        float f = total > 0 ? ((float) done / (float) total) : 1.0f;
                        report(progress, 0.35f + 0.50f * f, "codegen");
                    });
            checkCancelled();
            report(progress, 0.85f, "split");
            spRes = SplitRecomp.split(recompPath, outDir.resolve("gen"), chunkMb);
        } finally {
            Files.deleteIfExists(recompPath);
        }
        checkCancelled();
        report(progress, 0.97f, "entry");

        long entry = LaunchEntry.computeEntry(elf, base);
        Files.write(outDir.resolve("launch_entry.txt"),
                (LaunchEntry.formatEntryLine(entry) + "\n").getBytes(StandardCharsets.US_ASCII));
        report(progress, 1.00f, "done");

        return new AllResult(cgRes.emittedCount, cgRes.totalCount, spRes.chunkCount);
    }

    private static void report(ProgressListener progress, float fraction, String stage) {
        if (progress != null) {
            progress.onProgress(fraction, stage);
        }
    }

    private static void checkCancelled() throws InterruptedIOException {
        if (Thread.currentThread().isInterrupted()) {
            throw new InterruptedIOException("recomp cancelled");
        }
    }

    public static void main(String[] args) {
        try {
            int rc = run(args);
            if (rc != 0) {
                System.exit(rc);
            }
        } catch (Exception e) {
            System.err.println("error: " + e.getMessage());
            System.exit(1);
        }
    }

    private static int run(String[] args) throws Exception {
        if (args.length < 1) {
            printUsage();
            return 2;
        }
        String cmd = args[0];
        switch (cmd) {
            case "prxload": {
                if (args.length != 4) {
                    printUsage();
                    return 2;
                }
                Path elfPath = Paths.get(args[1]);
                long base = parseHex32(args[2]);
                Path outPath = Paths.get(args[3]);
                Elf rawElf = new Elf(elfPath, null);
                PrxLoad prx = new PrxLoad(rawElf, base);
                int n = prx.relocate();
                prx.writeImage(outPath);
                System.out.printf("loaded base=0x%08x entry=0x%08x relocations applied=%d%n",
                        base, (rawElf.rawEntry + base) & 0xFFFFFFFFL, n);
                return 0;
            }
            case "imports": {
                if (args.length != 4) {
                    printUsage();
                    return 2;
                }
                Path elfPath = Paths.get(args[1]);
                long base = parseHex32(args[2]);
                Path outPath = Paths.get(args[3]);
                Elf elf = new Elf(elfPath, base);
                NavigableMap<Long, Imports.ImportEntry> stubs = Imports.parseImports(elf);
                Imports.writeToml(stubs, outPath);
                System.out.printf("imports: %d stubs written to %s%n", stubs.size(), outPath);
                return 0;
            }
            case "analyze": {
                if (args.length != 4) {
                    printUsage();
                    return 2;
                }
                Path elfPath = Paths.get(args[1]);
                long base = parseHex32(args[2]);
                Path outPath = Paths.get(args[3]);
                Elf elf = new Elf(elfPath, base);
                Analyze.AnalysisResult res = Analyze.analyze(elf);
                Analyze.Model model = Analyze.buildModel(elf, res.functions);
                Analyze.emitToml(model, outPath);
                System.out.printf("analyze: %d functions written to %s%n", model.functions.size(), outPath);
                return 0;
            }
            case "entry": {
                if (args.length != 3) {
                    printUsage();
                    return 2;
                }
                Path elfPath = Paths.get(args[1]);
                long base = parseHex32(args[2]);
                long entry = LaunchEntry.computeEntry(elfPath, base);
                System.out.print(LaunchEntry.formatEntryLine(entry) + "\n");
                return 0;
            }
            case "codegen": {
                if (args.length != 6) {
                    printUsage();
                    return 2;
                }
                Path elfPath = Paths.get(args[1]);
                long base = parseHex32(args[2]);
                Path tomlPath = Paths.get(args[3]);
                Path hooksPath = Paths.get(args[4]);
                Path outPath = Paths.get(args[5]);
                Elf elf = new Elf(elfPath, base);
                Codegen.HooksConfig hooksCfg = Codegen.parseHooksFile(hooksPath);
                Codegen.Result res = Codegen.generate(elf, tomlPath, hooksCfg, outPath);
                System.out.printf("wrote %s: %d/%d functions (%d trapping stubs)%n",
                        outPath, res.emittedCount, res.totalCount, res.stubbed.size());
                return 0;
            }
            case "split": {
                if (args.length != 3) {
                    printUsage();
                    return 2;
                }
                Path srcPath = Paths.get(args[1]);
                Path outDir = Paths.get(args[2]);
                SplitRecomp.SplitResult res = SplitRecomp.split(srcPath, outDir);
                System.out.printf("%d functions -> %d chunks + tail in %s%n",
                        res.functionCount, res.chunkCount, outDir);
                return 0;
            }
            case "all": {
                if (args.length != 5) {
                    printUsage();
                    return 2;
                }
                Path elfPath = Paths.get(args[1]);
                long base = parseHex32(args[2]);
                Path hooksPath = Paths.get(args[3]);
                Path outDir = Paths.get(args[4]);
                AllResult res = runAll(elfPath, base, hooksPath, outDir, null);
                System.out.printf("all: %d/%d functions -> %d chunks + tail in %s%n",
                        res.emittedCount, res.totalCount, res.chunkCount, outDir.resolve("gen"));
                return 0;
            }
            default:
                printUsage();
                return 2;
        }
    }

    private static long parseHex32(String s) {
        if (s == null || s.isEmpty()) {
            throw new IllegalArgumentException("Empty hex value");
        }
        String clean = (s.startsWith("0x") || s.startsWith("0X")) ? s.substring(2) : s;
        if (clean.isEmpty()) {
            throw new IllegalArgumentException("Invalid hex value: " + s);
        }
        long v;
        try {
            v = Long.parseUnsignedLong(clean, 16);
        } catch (NumberFormatException e) {
            throw new IllegalArgumentException("Invalid hex value: " + s, e);
        }
        if (v < 0 || v > 0xFFFFFFFFL) {
            throw new IllegalArgumentException("Hex value out of 32-bit range: " + s);
        }
        return v;
    }

    private static void printUsage() {
        System.err.println("usage:");
        System.err.println("  RecompCli prxload <elf> <basehex> <out image.bin>");
        System.err.println("  RecompCli imports <elf> <basehex> <out imports.toml>");
        System.err.println("  RecompCli analyze <elf> <basehex> <out functions.toml>");
        System.err.println("  RecompCli entry <elf> <basehex>");
        System.err.println("  RecompCli codegen <elf> <basehex> <functions.toml> <hooksfile> <out recomp.c>");
        System.err.println("  RecompCli split <recomp.c> <outdir>");
        System.err.println("  RecompCli all <elf> <basehex> <hooksfile> <outdir>");
    }
}
