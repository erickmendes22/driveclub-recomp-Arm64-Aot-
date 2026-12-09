package org.driveclub.port;

import java.io.IOException;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.charset.StandardCharsets;
import java.security.MessageDigest;
import java.security.NoSuchAlgorithmException;
import java.util.Locale;

/** Look up a DATX v4300 entry and verify its path against the compressed name table. */
final class DatxQualityIndex {
    private static final String PACK = "global.rpk";
    private static final int MAX_PACK = 64 << 20;
    private static final long OLD_STYLE = (1408492800L + 11644473600L) * 10000000L;
    static final class Entry {
        final int chunkSize, volume, size, hash;
        final long offset;
        final byte[] md5;
        Entry(int chunkSize, int volume, int size, int hash, long offset, byte[] md5) {
            this.chunkSize = chunkSize; this.volume = volume; this.size = size;
            this.hash = hash; this.offset = offset; this.md5 = md5;
        }
        String volumeName() { return String.format(Locale.ROOT, "game%03d.dat", volume); }
        String describe() {
            return String.format(Locale.ROOT, "DATX %s: volume=%s hash=%08x offset=%d bytes=%d MD5=%s",
                    PACK, volumeName(), hash, offset, size, hex(md5));
        }
        void verify(byte[] extracted) throws IOException {
            if (extracted.length != size) throw bad("tamanho extraído não corresponde ao índice");
            byte[] actual;
            try { actual = MessageDigest.getInstance("MD5").digest(extracted); }
            catch (NoSuchAlgorithmException e) { throw new IOException("MD5 indisponível", e); }
            if (!MessageDigest.isEqual(md5, actual)) throw bad("MD5 esperado=" + hex(md5) + " obtido=" + hex(actual));
        }
    }
    private static IOException bad(String detail) { return new IOException("DATX " + PACK + ": " + detail); }
    private static String hex(byte[] data) {
        final char[] alphabet = "0123456789abcdef".toCharArray();
        char[] result = new char[data.length * 2];
        for (int i = 0; i < data.length; i++) {
            int n = Byte.toUnsignedInt(data[i]); result[2*i] = alphabet[n >>> 4]; result[2*i+1] = alphabet[n & 15];
        }
        return new String(result);
    }
    private static int hash(int a, int b, String path) {
        int r = 0;
        for (char c : path.toUpperCase(Locale.ROOT).toCharArray()) {
            a = Integer.remainderUnsigned(a * b, 0x7ffffffe);
            r = Integer.remainderUnsigned(r * a + c, 0x7fffffff);
        }
        return r;
    }
    private static String nameAt(ByteBuffer index, int dictSize, int namesStart, int namesEnd, int target) throws IOException {
        // Dictionary entries encode pairs. Expand with an explicit bounded stack,
        // in the same order as the game's filename decompressor.
        byte[] stack = new byte[256], name = new byte[256];
        int cursor = namesStart, pending = 0, length = 0, nameIndex = 0, steps = 0;
        while (nameIndex <= target) {
            if (++steps > 2048) throw bad("dicionário de nomes inválido");
            int token;
            if (pending != 0) token = Byte.toUnsignedInt(stack[--pending]);
            else {
                if (cursor >= namesEnd) throw bad("nomes truncados");
                token = Byte.toUnsignedInt(index.get(cursor++));
            }
            if (token >= 128) {
                int pair = token - 128;
                if (dictSize != 128 || pair >= dictSize || pending > stack.length - 2) throw bad("par de nomes inválido");
                stack[pending++] = index.get(0x3d + dictSize + pair);
                stack[pending++] = index.get(0x3d + pair);
            } else if (token == 0) {
                if (nameIndex++ == target) return new String(name, 0, length, StandardCharsets.UTF_8);
                steps = 0; length = 0;
            } else {
                if (length >= name.length - 1) throw bad("nome longo demais");
                name[length++] = (byte) token;
            }
        }
        throw bad("nome ausente");
    }
    static Entry read(ByteBuffer source) throws IOException {
        Entry entry = find(source, PACK);
        if (entry == null) throw bad("recurso ausente");
        return entry;
    }

    static Entry find(ByteBuffer source, String path) throws IOException {
        ByteBuffer index = source.duplicate().order(ByteOrder.LITTLE_ENDIAN);
        int limit = index.limit();
        if (limit < 65 || index.getInt(0) != 0x58544144 || index.getInt(4) != 4300) throw bad("índice ou versão inválida");
        int chunkSize = index.getInt(0x24), records = index.getInt(0x38);
        if (chunkSize <= 0 || chunkSize > 0x40000 || records <= 0 || records > 1_000_000) throw bad("cabeçalho inválido");
        int dictSize = Byte.toUnsignedInt(index.get(0x3c));
        if (dictSize > 128) throw bad("dicionário inválido");
        int namesAt = 0x3d + 2 * dictSize;
        if (namesAt > limit - 4) throw bad("nomes truncados");
        long marker = namesAt + 4L + Integer.toUnsignedLong(index.getInt(namesAt));
        if (marker > limit - 4L - records * 32L || index.getInt((int)marker) != 0x12345678) throw bad("registros truncados");
        int start = (int)marker + 4, want = hash(index.getInt(0x18), index.getInt(0x1c), path);
        int lo = 0, hi = records;
        while (lo < hi) {
            int mid = (lo + hi) / 2;
            if (Integer.compareUnsigned(index.getInt(start + 32 * mid + 12), want) < 0) lo = mid + 1;
            else hi = mid;
        }
        int record = start + 32 * lo;
        if (lo == records || index.getInt(record + 12) != want) return null;
        if (lo + 1 < records && index.getInt(record + 32 + 12) == want) throw bad("hash ambíguo");
        if (!path.equalsIgnoreCase(nameAt(index, dictSize, namesAt + 4, (int)marker, lo))) throw bad("nome não corresponde ao hash");
        long location = index.getLong(record);
        int size = index.getInt(record + 8);
        if (size <= 0 || size > MAX_PACK) throw bad("tamanho inválido");
        int bits = index.getLong(8) <= OLD_STYLE ? 8 : 16;
        int volume = (int)(location & ((1L << bits) - 1));
        byte[] md5 = new byte[16]; index.position(record + 16); index.get(md5);
        return new Entry(chunkSize, volume, size, want, location >>> bits, md5);
    }
}
