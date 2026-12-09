package org.driveclub.port;

import java.io.FileNotFoundException;
import java.io.IOException;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.channels.FileChannel;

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

        DatxQualityIndex.Entry entry = DatxQualityIndex.read(readIndex(files));
        diagnostic.accept(entry.describe());
        try (FileChannel file = files.open(entry.volumeName())) {
            byte[] pack = readEntry(file, entry);
            diagnostic.accept("DATX global.rpk: MD5 original confirmado");
            return pack;
        }
    }

    static ByteBuffer readIndex(OpenFile files) throws IOException {
        try (FileChannel file = files.open("game.ndx")) {
            return read(file, 0, bounded(file.size(), MAX_PACK));
        }
    }

    static byte[] readEntry(FileChannel file, DatxQualityIndex.Entry entry) throws IOException {
        byte[] data = extract(file, entry.chunkSize, entry.offset, entry.size);
        entry.verify(data);
        return data;
    }

    private static byte[] extract(FileChannel file, int chunkSize, long offset, int size) throws IOException {
        ByteBuffer header = read(file, 0, 0x24);
        if (!magic(header, 0, "DATF") || !magic(header, 0x20, "CHNK") ||
                header.getInt(0x1c) != chunkSize) throw invalid("volume DATF");
        int chunks = bounded(header.getInt(0x18), 4_000_000);
        ByteBuffer table = read(file, 0x24, chunks * 4 + 4);
        if (!magic(table, chunks * 4, "DATA")) throw invalid("tabela DATF");
        long first = offset / chunkSize, last = (offset + size - 1) / chunkSize;
        if (last >= chunks) throw invalid("posição do recurso");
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
