package org.driveclub.port;

import java.io.FileNotFoundException;
import java.io.IOException;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.channels.FileChannel;
import java.util.Locale;

final class ArchiveQuality {
    static final String PACK = "global.rpk";
    static final int DISTANT_CASTERS = 1, MIRROR_LOD = 2, DISTANT_FILTER = 4, LOCAL_SPOTS = 8;
    private static final int MAX_PACK = 64 << 20;

    interface OpenFile { FileChannel open(String name) throws IOException; }

    static byte[] readPack(OpenFile files) throws IOException {
        return readPack(files, ignored -> {});
    }

    static byte[] readPack(OpenFile files, java.util.function.Consumer<String> diagnostic) throws IOException {
        try (FileChannel loose = files.open(PACK)) {
            diagnostic.accept("global.rpk: recurso externo já presente");
            return read(loose, 0, bounded(loose.size(), MAX_PACK)).array();
        } catch (FileNotFoundException absent) {
            // A normal installation keeps global.rpk inside the DATX volumes.
        }

        ByteBuffer index;
        try (FileChannel file = files.open("game.ndx")) {
            index = read(file, 0, bounded(file.size(), MAX_PACK));
        }
        if (index.capacity() < 64 || !magic(index, 0, "DATX")) throw invalid("índice DATX");
        int chunkSize = bounded(index.getInt(0x24), 0x40000);
        int records = bounded(index.getInt(0x38), 1_000_000);
        int namesAt = 0x3d + 2 * Byte.toUnsignedInt(index.get(0x3c));
        if (namesAt > index.capacity() - 4) throw invalid("nomes DATX");
        long marker = namesAt + 4L + Integer.toUnsignedLong(index.getInt(namesAt));
        if (marker > index.capacity() - 4L - records * 32L ||
                index.getInt((int) marker) != 0x12345678) throw invalid("registros DATX");
        int start = (int) marker + 4;
        int hash = archiveHash(index.getInt(0x18), index.getInt(0x1c));
        int lo = 0, hi = records;
        while (lo < hi) {
            int mid = (lo + hi) / 2;
            if (Integer.compareUnsigned(index.getInt(start + 32 * mid + 12), hash) < 0) lo = mid + 1;
            else hi = mid;
        }
        int record = start + 32 * lo;
        if (lo == records || index.getInt(record + 12) != hash) throw invalid("global.rpk ausente no DATX");
        if (lo + 1 < records && index.getInt(record + 32 + 12) == hash)
            throw invalid("hash global.rpk ambíguo no DATX");
        long location = index.getLong(record);
        int size = bounded(index.getInt(record + 8), MAX_PACK);
        int volumeBits = index.getLong(8) <= (1408492800L + 11644473600L) * 10000000L ? 8 : 16;
        int volume = (int) (location & ((1L << volumeBits) - 1));
        String volumeName = String.format(Locale.ROOT, "game%03d.dat", volume);
        diagnostic.accept(String.format(Locale.ROOT,
                "DATX global.rpk: volume=%s hash=%08x offset=%d bytes=%d", volumeName, hash,
                location >>> volumeBits, size));
        try (FileChannel file = files.open(volumeName)) {
            return extract(file, chunkSize, location >>> volumeBits, size);
        }
    }

    private static byte[] extract(FileChannel file, int chunkSize, long offset, int size) throws IOException {
        ByteBuffer header = read(file, 0, 0x24);
        if (!magic(header, 0, "DATF") || !magic(header, 0x20, "CHNK") ||
                header.getInt(0x1c) != chunkSize) throw invalid("volume DATF");
        int chunks = bounded(header.getInt(0x18), 4_000_000);
        ByteBuffer table = read(file, 0x24, chunks * 4 + 4);
        if (!magic(table, chunks * 4, "DATA")) throw invalid("tabela DATF");
        long first = offset / chunkSize, last = (offset + size - 1) / chunkSize;
        if (last >= chunks) throw invalid("posição de global.rpk");
        long position = 0x28L + chunks * 4L;
        for (int i = 0; i < first; i++) position += Integer.toUnsignedLong(table.getInt(i * 4));
        byte[] result = new byte[size];
        int written = 0;
        for (int i = (int) first; i <= last; i++) {
            int stored = table.getInt(i * 4);
            if (stored < 0 || stored > chunkSize + 4096) throw invalid("bloco DATF");
            byte[] plain;
            if (stored == 0) {
                plain = new byte[chunkSize];
            } else {
                ByteBuffer bytes = read(file, position, stored);
                if (stored == chunkSize) plain = bytes.array();
                else if (stored > 4 && bytes.getInt(0) == chunkSize) plain = inflate(bytes.array(), chunkSize);
                else throw invalid("tamanho do bloco DATF");
            }
            int from = i == first ? (int) (offset % chunkSize) : 0;
            int count = Math.min(chunkSize - from, size - written);
            System.arraycopy(plain, from, result, written, count);
            written += count;
            position += stored;
        }
        return result;
    }

    // Same raw-block encoding as the desktop DATX extractor.
    private static byte[] inflate(byte[] bytes, int length) throws IOException {
        byte[] result = new byte[length];
        int in = 4, out = 0;
        while (in < bytes.length) {
            int token = Byte.toUnsignedInt(bytes[in++]);
            int literals = token >>> 4;
            if (literals == 15) {
                int next;
                do {
                    if (in >= bytes.length) throw invalid("literais LZ4");
                    next = Byte.toUnsignedInt(bytes[in++]);
                    literals += next;
                } while (next == 255);
            }
            if (literals > bytes.length - in || literals > length - out) throw invalid("literais LZ4");
            System.arraycopy(bytes, in, result, out, literals);
            in += literals;
            out += literals;
            if (in == bytes.length) break;
            if (bytes.length - in < 2) throw invalid("distância LZ4");
            int distance = Byte.toUnsignedInt(bytes[in++]) | (Byte.toUnsignedInt(bytes[in++]) << 8);
            int match = token & 15;
            if (match == 15) {
                int next;
                do {
                    if (in >= bytes.length) throw invalid("repetição LZ4");
                    next = Byte.toUnsignedInt(bytes[in++]);
                    match += next;
                } while (next == 255);
            }
            match += 4;
            if (distance == 0 || distance > out || match > length - out) throw invalid("repetição LZ4");
            while (match-- > 0) {
                result[out] = result[out - distance];
                out++;
            }
        }
        if (out != length) throw invalid("saída LZ4");
        return result;
    }

    private static int archiveHash(int a, int b) {
        int hash = 0;
        for (char c : PACK.toUpperCase(Locale.ROOT).toCharArray()) {
            a = Integer.remainderUnsigned(a * b, 0x7ffffffe);
            hash = Integer.remainderUnsigned(hash * a + c, 0x7fffffff);
        }
        return hash;
    }

    private static int bounded(long size, int limit) throws IOException {
        if (size <= 0 || size > limit) throw invalid("tamanho fora do limite");
        return (int) size;
    }

    private static ByteBuffer read(FileChannel file, long position, int size) throws IOException {
        if (position < 0 || position > file.size() - size) throw invalid("arquivo truncado");
        ByteBuffer data = ByteBuffer.allocate(size).order(ByteOrder.LITTLE_ENDIAN);
        while (data.hasRemaining()) {
            if (file.read(data, position + data.position()) <= 0) throw invalid("arquivo truncado");
        }
        return data;
    }

    private static boolean magic(ByteBuffer bytes, int at, String value) {
        for (int i = 0; i < value.length(); ++i) if (bytes.get(at + i) != value.charAt(i)) return false;
        return true;
    }

    private static IOException invalid(String detail) { return new IOException("Qualidade da corrida: " + detail); }

    static int apply(byte[] pack, int requested) throws IOException {
        return ArchiveQualityEditor.apply(pack, requested);
    }
}
