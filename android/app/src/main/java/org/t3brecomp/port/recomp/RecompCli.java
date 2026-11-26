package org.t3brecomp.port.recomp;

import java.nio.file.Path;
import java.nio.file.Paths;
import java.util.NavigableMap;

/**
 * Command-line entry point for the Java recompilation pipeline.
 */
public final class RecompCli {
    private RecompCli() {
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
    }
}
