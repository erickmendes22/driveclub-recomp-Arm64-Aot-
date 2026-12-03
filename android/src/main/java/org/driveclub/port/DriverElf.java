package org.driveclub.port;

import java.io.IOException;
import java.io.RandomAccessFile;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.charset.StandardCharsets;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.Collections;
import java.util.List;

/** Bounded structural validation; loading/probing the driver remains the native loader's job. */
final class DriverElf {
    static final class Info {
        final List<String> needed;
        final String soname;
        final int normalizedSearchPaths;
        Info(List<String> needed, String soname, int normalizedSearchPaths) {
            this.needed = Collections.unmodifiableList(needed);
            this.soname = soname;
            this.normalizedSearchPaths = normalizedSearchPaths;
        }
    }
    private static final class Segment {
        long offset, address, bytes, memory;
        Segment(ByteBuffer p) { offset = p.getLong(8); address = p.getLong(16); bytes = p.getLong(32); memory = p.getLong(40); }
    }
    private static IOException invalid(String reason) { return new IOException("Biblioteca ELF inválida: " + reason); }
    private static void range(long offset, long count, long length) throws IOException {
        if (offset < 0 || count < 0 || offset > length || count > length - offset) throw invalid("intervalo fora do arquivo");
    }
    private static ByteBuffer read(RandomAccessFile file, long offset, int count) throws IOException {
        range(offset, count, file.length());
        byte[] bytes = new byte[count]; file.seek(offset); file.readFully(bytes);
        return ByteBuffer.wrap(bytes).order(ByteOrder.LITTLE_ENDIAN);
    }
    private static long mapped(List<Segment> loads, long address, long count) throws IOException {
        for (Segment s : loads) if (address >= s.address && address - s.address <= s.bytes
                && count <= s.bytes - (address - s.address)) return s.offset + address - s.address;
        throw invalid("tabela dinâmica fora dos segmentos carregáveis");
    }
    private static String string(byte[] strings, long at) throws IOException {
        if (at < 0 || at >= strings.length) throw invalid("índice de texto inválido");
        int end = (int) at;
        while (end < strings.length && strings[end] != 0) ++end;
        if (end == strings.length || end - at > 4096) throw invalid("texto dinâmico sem terminador");
        return new String(strings, (int) at, end - (int) at, StandardCharsets.UTF_8);
    }
    static boolean libraryName(String name) {
        return name != null && name.length() <= 200
                && name.matches("[A-Za-z0-9_][A-Za-z0-9._+@-]*\\.so(?:\\.[A-Za-z0-9._+@-]+)?");
    }
    static Info inspect(Path path, boolean mainDriver) throws IOException {
        return inspect(path, mainDriver, false);
    }
    /** Prepare only the private staging copy. The namespace already searches its driver directory. */
    static Info prepare(Path path, boolean mainDriver) throws IOException {
        return inspect(path, mainDriver, true);
    }
    private static Info inspect(Path path, boolean mainDriver, boolean prepare) throws IOException {
        try (RandomAccessFile file = new RandomAccessFile(path.toFile(), prepare ? "rw" : "r")) {
            ByteBuffer h = read(file, 0, 64);
            if (h.getInt(0) != 0x464c457f || h.get(4) != 2 || h.get(5) != 1 || h.get(6) != 1
                    || h.getShort(16) != 3 || h.getShort(18) != 183 || h.getInt(20) != 1
                    || Short.toUnsignedInt(h.getShort(52)) != 64)
                throw invalid("é necessário um objeto compartilhado ARM64, ELF64 little-endian");
            int count = Short.toUnsignedInt(h.getShort(56));
            long programs = h.getLong(32);
            if (Short.toUnsignedInt(h.getShort(54)) != 56 || count == 0 || count > 256 || programs < 64)
                throw invalid("cabeçalhos de programa inválidos");
            range(programs, (long) count * 56, file.length());
            List<Segment> loads = new ArrayList<>();
            Segment dynamic = null;
            boolean executable = false;
            for (int i = 0; i < count; ++i) {
                ByteBuffer p = read(file, programs + i * 56L, 56);
                int kind = p.getInt(0);
                Segment s = new Segment(p);
                range(s.offset, s.bytes, file.length());
                if (s.address < 0 || s.memory < s.bytes || s.memory > Long.MAX_VALUE - s.address)
                    throw invalid("segmento inválido");
                if (kind == 3) throw invalid("executável com interpretador não é um driver");
                if (kind == 1) {
                    long alignment = p.getLong(48);
                    if (alignment < 0 || (alignment > 1 && ((alignment & (alignment - 1)) != 0
                            || s.offset % alignment != s.address % alignment))) throw invalid("alinhamento inválido");
                    loads.add(s); executable |= (p.getInt(4) & 1) != 0;
                } else if (kind == 2) {
                    if (dynamic != null) throw invalid("tabela dinâmica duplicada");
                    dynamic = s;
                }
            }
            if (loads.isEmpty() || !executable || dynamic == null || dynamic.bytes < 16
                    || dynamic.bytes > 1024 * 1024 || dynamic.bytes % 16 != 0)
                throw invalid("segmentos de código/dinâmicos ausentes");
            if (mapped(loads, dynamic.address, dynamic.bytes) != dynamic.offset)
                throw invalid("tabela dinâmica não corresponde ao segmento carregável");
            long stringsAddress = -1, stringsSize = -1, symbolsAddress = -1, symbolSize = -1;
            long hashAddress = -1, gnuHashAddress = -1, soname = -1;
            List<Long> needed = new ArrayList<>(), paths = new ArrayList<>(), pathValues = new ArrayList<>();
            boolean terminated = false;
            for (long at = dynamic.offset; at < dynamic.offset + dynamic.bytes; at += 16) {
                ByteBuffer d = read(file, at, 16); long tag = d.getLong(), value = d.getLong();
                if (tag == 0) { terminated = true; break; }
                if (tag == 1) { if (needed.size() >= 128) throw invalid("dependências demais"); needed.add(value); }
                else if (tag == 5) stringsAddress = value;
                else if (tag == 10) stringsSize = value;
                else if (tag == 6) symbolsAddress = value;
                else if (tag == 11) symbolSize = value;
                else if (tag == 4) hashAddress = value;
                else if (tag == 0x6ffffef5L) gnuHashAddress = value;
                else if (tag == 14) soname = value;
                else if (tag == 15 || tag == 29) { paths.add(value); pathValues.add(at + 8); }
            }
            if (!terminated || stringsSize <= 0 || stringsSize > 16 * 1024 * 1024)
                throw invalid("tabela de textos inválida");
            byte[] strings = read(file, mapped(loads, stringsAddress, stringsSize), (int) stringsSize).array();
            if (strings[0] != 0) throw invalid("índice zero da tabela de textos não está vazio");
            List<String> dependencies = new ArrayList<>();
            for (long offset : needed) {
                String name = string(strings, offset);
                if (!libraryName(name)) {
                    String visible = name.substring(0, Math.min(200, name.length()))
                            .replaceAll("[^ -~]", "?");
                    throw invalid("dependência DT_NEEDED inválida em " + path.getFileName()
                            + " (\"" + visible + "\")");
                }
                if (!dependencies.contains(name)) dependencies.add(name);
            }
            List<Long> normalize = new ArrayList<>();
            for (int i = 0; i < paths.size(); ++i) {
                String search = string(strings, paths.get(i));
                if (!search.isEmpty() && !search.equals("$ORIGIN") && !search.equals("${ORIGIN}")) {
                    if (!prepare) throw invalid("caminho de busca ainda não preparado para a instalação privada");
                    normalize.add(pathValues.get(i));
                }
            }
            String ownName = soname < 0 ? "" : string(strings, soname);
            if (!ownName.isEmpty() && !libraryName(ownName)) throw invalid("SONAME inválido");
            if (mainDriver) {
                if (symbolSize != 24 || symbolsAddress < 0) throw invalid("símbolos dinâmicos ausentes");
                long symbols = 0;
                if (hashAddress >= 0) {
                    ByteBuffer hash = read(file, mapped(loads, hashAddress, 8), 8);
                    symbols = Integer.toUnsignedLong(hash.getInt(4));
                } else if (gnuHashAddress >= 0) {
                    ByteBuffer hash = read(file, mapped(loads, gnuHashAddress, 16), 16);
                    long buckets = Integer.toUnsignedLong(hash.getInt(0));
                    long first = Integer.toUnsignedLong(hash.getInt(4));
                    long bloom = Integer.toUnsignedLong(hash.getInt(8));
                    if (buckets == 0 || buckets > 1048576 || bloom == 0 || bloom > 1048576 || first > 1048576)
                        throw invalid("hash de símbolos inválido");
                    long bucketAddress = gnuHashAddress + 16 + bloom * 8;
                    ByteBuffer table = read(file, mapped(loads, bucketAddress, buckets * 4), (int) buckets * 4);
                    long last = 0;
                    while (table.hasRemaining()) last = Math.max(last, Integer.toUnsignedLong(table.getInt()));
                    symbols = first;
                    if (last != 0) {
                        if (last < first || last > 1048576) throw invalid("índice de símbolo inválido");
                        long chains = bucketAddress + buckets * 4;
                        for (long i = last; ; ++i) {
                            if (i >= 1048576) throw invalid("cadeia de símbolos excessiva");
                            long address = chains + (i - first) * 4;
                            int link = read(file, mapped(loads, address, 4), 4).getInt();
                            if ((link & 1) != 0) { symbols = i + 1; break; }
                        }
                    }
                }
                if (symbols == 0 || symbols > 1048576) throw invalid("hash de símbolos ausente/inválido");
                long symbolOffset = mapped(loads, symbolsAddress, symbols * 24);
                boolean hal = false;
                for (long i = 0; i < symbols; ++i) {
                    ByteBuffer symbol = read(file, symbolOffset + i * 24, 24);
                    int binding = (symbol.get(4) & 255) >> 4, visibility = symbol.get(5) & 3;
                    if (symbol.getShort(6) != 0 && (binding == 1 || binding == 2)
                            && (visibility == 0 || visibility == 3)
                            && string(strings, Integer.toUnsignedLong(symbol.getInt(0))).equals("HMI")) { hal = true; break; }
                }
                if (!hal) throw invalid("entrada Android Vulkan HAL (HMI) ausente");
            }
            // Turnip packages may retain build-host RPATH/RUNPATH, colon-separated
            // lists, or ${ORIGIN}/... paths. Do not reject an otherwise valid HAL,
            // and do not let those paths add search locations. All packaged .so
            // dependencies live beside meta.json and the native namespace puts
            // that directory first. Blank only each dynamic entry's string index:
            // editing the string itself could corrupt a shared NEEDED/SONAME.
            // Validation is complete before the first write; ELF offsets, strings,
            // code and dependencies remain unchanged. Empty and plain ORIGIN
            // entries already accepted by 0.12 remain byte-identical on reinstall.
            for (long at : normalize) { file.seek(at); file.writeLong(0); }
            return new Info(dependencies, ownName, normalize.size());
        }
    }
}
