package org.t3brecomp.port.recomp;

import java.io.BufferedReader;
import java.io.BufferedWriter;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.DirectoryStream;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.List;

/**
 * Streaming splitter for generated {@code recomp.c}, ported from {@code tools/split_recomp.py}.
 * Reads {@code recomp.c} line-by-line without holding the full file in memory and writes
 * {@code recomp_prelude.h}, {@code recomp_NNN.c}, and {@code recomp_tail.c}.
 */
public final class SplitRecomp {
    private static final int IO_BUF_SIZE = 65536;
    private static final double DEFAULT_CHUNK_MB = 4.0;
    private static final String NL = System.lineSeparator();
    private static final String CHUNK_HEADER = "#include \"recomp_prelude.h\"" + NL + NL;

    public static final class SplitResult {
        public final int functionCount;
        public final int chunkCount;

        public SplitResult(int functionCount, int chunkCount) {
            this.functionCount = functionCount;
            this.chunkCount = chunkCount;
        }
    }

    private SplitRecomp() {
    }

    public static SplitResult split(Path srcPath, Path outDir) throws IOException {
        return split(srcPath, outDir, DEFAULT_CHUNK_MB);
    }

    public static SplitResult split(Path srcPath, Path outDir, double chunkMb) throws IOException {
        Files.createDirectories(outDir);
        deleteOldChunks(outDir);

        long limit = (long) (chunkMb * 1024.0 * 1024.0);
        int funcCount = 0;
        int chunkIndex = 0;
        long chunkSize = 0L;
        boolean inPrelude = true;
        boolean inTail = false;
        int depth = 0;
        long bodyStartLine = 0L;
        long lineNo = 0L;
        boolean firstBodyInChunk = true;
        boolean firstLineInBody = true;

        List<String> bodyLines = new ArrayList<>(64);
        BufferedWriter preludeWriter = null;
        BufferedWriter chunkWriter = null;
        BufferedWriter tailWriter = null;

        try (LineScanner scanner = new LineScanner(Files.newBufferedReader(srcPath, StandardCharsets.UTF_8))) {
            preludeWriter = new BufferedWriter(
                    Files.newBufferedWriter(outDir.resolve("recomp_prelude.h"), StandardCharsets.UTF_8),
                    IO_BUF_SIZE);
            preludeWriter.write("#pragma once");
            preludeWriter.write(NL);

            String line;
            while ((line = scanner.nextLine()) != null) {
                if (inPrelude) {
                    if (isBodyStart(line)) {
                        inPrelude = false;
                        preludeWriter.close();
                        preludeWriter = null;
                    } else {
                        if (line.startsWith("static ") && !line.startsWith("static inline")) {
                            preludeWriter.write("static inline ");
                            preludeWriter.write(line, 7, line.length() - 7);
                        } else {
                            preludeWriter.write(line);
                        }
                        preludeWriter.write(NL);
                        lineNo++;
                        continue;
                    }
                }

                if (inTail) {
                    tailWriter.write(NL);
                    tailWriter.write(line);
                    lineNo++;
                    continue;
                }

                if (depth == 0 && !isBlank(line)) {
                    if (!isBodyStart(line)) {
                        inTail = true;
                        if (chunkWriter != null) {
                            chunkWriter.write(NL);
                            chunkWriter.close();
                            chunkWriter = null;
                            chunkIndex++;
                        }
                        tailWriter = new BufferedWriter(
                                Files.newBufferedWriter(outDir.resolve("recomp_tail.c"), StandardCharsets.UTF_8),
                                IO_BUF_SIZE);
                        tailWriter.write(CHUNK_HEADER);
                        tailWriter.write(line);
                        lineNo++;
                        continue;
                    }
                    bodyStartLine = lineNo;
                    bodyLines.clear();
                }

                if (depth > 0 || !isBlank(line)) {
                    bodyLines.add(line);
                } else if (!bodyLines.isEmpty()) {
                    bodyLines.add(line);
                }

                depth += countChar(line, '{') - countChar(line, '}');
                if (depth == 0 && line.startsWith("}")) {
                    long bodyLen = 0L;
                    int blCount = bodyLines.size();
                    for (int i = 0; i < blCount; i++) {
                        bodyLen += bodyLines.get(i).length();
                    }
                    if (blCount > 1) {
                        bodyLen += (blCount - 1);
                    }

                    if (chunkWriter == null) {
                        chunkWriter = openChunk(outDir, chunkIndex);
                        chunkWriter.write(CHUNK_HEADER);
                        chunkSize = 0L;
                        firstBodyInChunk = true;
                    }
                    if (!firstBodyInChunk) {
                        chunkWriter.write(NL);
                    }
                    firstBodyInChunk = false;

                    firstLineInBody = true;
                    for (int i = 0; i < blCount; i++) {
                        if (!firstLineInBody) {
                            chunkWriter.write(NL);
                        }
                        firstLineInBody = false;
                        chunkWriter.write(bodyLines.get(i));
                    }
                    bodyLines.clear();
                    funcCount++;
                    chunkSize += bodyLen;

                    if (chunkSize >= limit) {
                        chunkWriter.write(NL);
                        chunkWriter.close();
                        chunkWriter = null;
                        chunkIndex++;
                    }
                }
                lineNo++;
            }

            if (depth != 0) {
                throw new IOException("unbalanced braces near line " + bodyStartLine);
            }
            if (preludeWriter != null) {
                preludeWriter.write(NL);
                preludeWriter.close();
                preludeWriter = null;
            }
            if (chunkWriter != null) {
                chunkWriter.write(NL);
                chunkWriter.close();
                chunkWriter = null;
                chunkIndex++;
            }
            if (tailWriter == null) {
                tailWriter = new BufferedWriter(
                        Files.newBufferedWriter(outDir.resolve("recomp_tail.c"), StandardCharsets.UTF_8),
                        IO_BUF_SIZE);
                tailWriter.write(CHUNK_HEADER);
            }
            tailWriter.write(NL);
            tailWriter.close();
            tailWriter = null;
        } finally {
            closeQuietly(preludeWriter);
            closeQuietly(chunkWriter);
            closeQuietly(tailWriter);
        }

        return new SplitResult(funcCount, chunkIndex);
    }

    private static BufferedWriter openChunk(Path outDir, int index) throws IOException {
        String name = String.format("recomp_%03d.c", index);
        return new BufferedWriter(
                Files.newBufferedWriter(outDir.resolve(name), StandardCharsets.UTF_8),
                IO_BUF_SIZE);
    }

    private static void deleteOldChunks(Path outDir) throws IOException {
        try (DirectoryStream<Path> ds = Files.newDirectoryStream(outDir, "recomp_*.c")) {
            for (Path p : ds) {
                Files.deleteIfExists(p);
            }
        }
    }

    private static void closeQuietly(BufferedWriter w) {
        if (w != null) {
            try {
                w.close();
            } catch (IOException ignored) {
            }
        }
    }

    /**
     * Matches {@code ^void f_[0-9a-fA-F]+\(CpuState \*s\)\s*\{} without regex overhead.
     */
    static boolean isBodyStart(String line) {
        int len = line.length();
        if (!line.startsWith("void f_")) {
            return false;
        }
        int i = 7;
        int hexStart = i;
        while (i < len && isHexDigit(line.charAt(i))) {
            i++;
        }
        if (i == hexStart) {
            return false;
        }
        String sig = "(CpuState *s)";
        if (i + sig.length() >= len || !line.startsWith(sig, i)) {
            return false;
        }
        i += sig.length();
        while (i < len && Character.isWhitespace(line.charAt(i))) {
            i++;
        }
        return i < len && line.charAt(i) == '{';
    }

    private static boolean isHexDigit(char c) {
        return (c >= '0' && c <= '9')
                || (c >= 'a' && c <= 'f')
                || (c >= 'A' && c <= 'F');
    }

    private static boolean isBlank(String s) {
        for (int i = 0, n = s.length(); i < n; i++) {
            if (!Character.isWhitespace(s.charAt(i))) {
                return false;
            }
        }
        return true;
    }

    private static int countChar(String s, char target) {
        int count = 0;
        for (int i = 0, n = s.length(); i < n; i++) {
            if (s.charAt(i) == target) {
                count++;
            }
        }
        return count;
    }

    /**
     * Splits input on {@code '\n'} (stripping preceding {@code '\r'}), matching Python's
     * {@code text.split("\n")} including trailing empty line after a final newline.
     */
    private static final class LineScanner implements AutoCloseable {
        private final BufferedReader reader;
        private final char[] buf = new char[IO_BUF_SIZE];
        private int pos = 0;
        private int lim = 0;
        private boolean eof = false;
        private boolean emitFinalEmpty = false;
        private final StringBuilder lineBuf = new StringBuilder(512);

        LineScanner(BufferedReader reader) {
            this.reader = reader;
        }

        String nextLine() throws IOException {
            if (emitFinalEmpty) {
                emitFinalEmpty = false;
                return "";
            }
            if (eof && pos >= lim) {
                return null;
            }
            lineBuf.setLength(0);
            while (true) {
                if (pos >= lim) {
                    lim = reader.read(buf, 0, buf.length);
                    pos = 0;
                    if (lim < 0) {
                        eof = true;
                        lim = 0;
                        return lineBuf.toString();
                    }
                }
                int start = pos;
                while (pos < lim) {
                    if (buf[pos] == '\n') {
                        int end = pos;
                        if (end > start && buf[end - 1] == '\r') {
                            end--;
                        } else if (end == start && lineBuf.length() > 0 && lineBuf.charAt(lineBuf.length() - 1) == '\r') {
                            lineBuf.setLength(lineBuf.length() - 1);
                        }
                        lineBuf.append(buf, start, end - start);
                        pos++;
                        if (pos >= lim) {
                            int next = reader.read(buf, 0, buf.length);
                            pos = 0;
                            if (next < 0) {
                                eof = true;
                                lim = 0;
                                emitFinalEmpty = true;
                            } else {
                                lim = next;
                            }
                        }
                        return lineBuf.toString();
                    }
                    pos++;
                }
                lineBuf.append(buf, start, lim - start);
            }
        }

        @Override
        public void close() throws IOException {
            reader.close();
        }
    }
}
