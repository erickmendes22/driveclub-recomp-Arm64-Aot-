package org.driveclub.port;

import java.io.IOException;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Locale;
import java.util.function.Consumer;

/** Resolve the actual XML resource by the EVOS resource table, never by scanning the pack. */
final class RpkViewportResource {
    private static final int XML_TYPE = 39;
    private static final int MAX_XML = 4 << 20;
    private static IOException bad(String detail) { return new IOException("RPK viewportquality: " + detail); }
    private static void need(ByteBuffer b, long n) throws IOException {
        if (n < 0 || n > b.remaining()) throw bad("tabela truncada");
    }
    private static int number(ByteBuffer b) throws IOException {
        need(b, 4); int n = b.getInt();
        if (n < 0) throw bad("tamanho inválido");
        return n;
    }
    private static int count(ByteBuffer b) throws IOException { need(b, 2); return Short.toUnsignedInt(b.getShort()); }
    private static void skip(ByteBuffer b, long n) throws IOException { need(b, n); b.position(b.position() + (int)n); }
    private static void magic(ByteBuffer b, String s) throws IOException {
        need(b, s.length());
        for (int i = 0; i < s.length(); i++) if (b.get() != s.charAt(i)) throw bad("cabeçalho inválido: " + s);
    }
    private static byte[] pool(ByteBuffer b, int n) throws IOException { need(b, n); byte[] out = new byte[n]; b.get(out); return out; }
    private static boolean targetName(byte[] pool, int offset) throws IOException {
        if (offset >= pool.length) throw bad("nome fora da tabela");
        int end = offset;
        while (end < pool.length && pool[end] != 0) ++end;
        if (end == pool.length) throw bad("nome sem terminador");
        String name = new String(pool, offset, end - offset, StandardCharsets.UTF_8).replace('\\', '/').toLowerCase(Locale.ROOT);
        name = name.substring(name.lastIndexOf('/') + 1);
        return name.equals("viewportquality.xml") || name.equals("viewportquality");
    }
    private static final class Entry {
        final long uid; final int size, offset; final boolean named;
        Entry(long uid, int size, int offset, boolean named) { this.uid = uid; this.size = size; this.offset = offset; this.named = named; }
    }
    static int apply(byte[] pack, int requested, Consumer<String> diagnostic) throws IOException {
        if (requested == 0) return 0;
        ByteBuffer b = ByteBuffer.wrap(pack).order(ByteOrder.LITTLE_ENDIAN);
        magic(b, "EVOSLITL");
        int title = number(b);
        if (title != "Resource PacK file".length()) throw bad("assinatura do pacote");
        magic(b, "Resource PacK file");
        number(b); // TOC size; the table itself is bounded below.
        int toc = number(b);
        if (toc < b.position() || toc > pack.length - 24) throw bad("posição da tabela");
        b.position(toc);
        magic(b, "EVOSLITL");
        need(b, 12); long infoId = b.getLong(); int version = b.getInt();
        if ((infoId >>> 48) != 1 || number(b) != 0x11111111) throw bad("bloco ResourceInfo");
        int entries = number(b);
        if (entries > 1_000_000) throw bad("número de recursos");
        number(b); number(b); // aliases and dependencies
        int namesSize = number(b), pathsSize = number(b);
        if (Integer.compareUnsigned(version, 0x40002) >= 0) skip(b, 8);
        skip(b, 8); // root identifier
        byte[] names = pool(b, namesSize), paths = pool(b, pathsSize);
        ArrayList<Entry> xml = new ArrayList<>();
        ArrayList<Integer> offsets = new ArrayList<>();
        for (int i = 0; i < entries; ++i) {
            need(b, 16); long uid = b.getLong(); int size = number(b), offset = number(b);
            if (offset >= pack.length) throw bad("posição de recurso fora do pacote");
            offsets.add(offset);
            skip(b, 8L * count(b));
            boolean named = false;
            int n = count(b);
            for (int j = 0; j < n; j++) named |= targetName(names, number(b));
            n = count(b);
            for (int j = 0; j < n; j++) named |= targetName(paths, number(b));
            if ((uid >>> 48) == XML_TYPE) xml.add(new Entry(uid, size, offset, named));
        }
        Entry selected = null;
        for (Entry e : xml) if (e.named) {
            if (selected != null) throw bad("viewportquality.xml ambíguo");
            selected = e;
        }
        if (selected == null) throw bad("viewportquality.xml ausente nos nomes de " + xml.size() + " recursos XML");
        // The TOC resource size includes the EVOS header. A readable byte
        // after the record may still belong to the following resource.
        final int xmlHeaderSize = 8 + 8 + 4 + 4;
        long declaredEnd = (long) selected.offset + selected.size;
        if (selected.size < xmlHeaderSize || declaredEnd > pack.length)
            throw bad("registro XML fora do pacote");
        int boundary = (int) declaredEnd;
        if (toc > selected.offset) boundary = Math.min(boundary, toc);
        for (int offset : offsets) if (offset > selected.offset) boundary = Math.min(boundary, offset);
        b.position(selected.offset);
        b.limit(boundary);
        magic(b, "EVOSLITL");
        need(b, 12);
        if (b.getLong() != selected.uid) throw bad("identificador XML não corresponde à tabela");
        int xmlVersion = b.getInt();
        int length = number(b);
        if (length == 0 || length > MAX_XML || length > selected.size - xmlHeaderSize)
            throw bad("tamanho XML inválido");
        need(b, length);
        int payload = b.position();
        byte[] document = Arrays.copyOfRange(pack, payload, payload + length);
        diagnostic.accept(String.format(Locale.ROOT, "viewportquality.xml UID=%016x versão=%08x offset=%d bytes=%d RPK=%d",
                selected.uid, xmlVersion, payload, length, pack.length));
        int applied = ArchiveQualityEditor.applyResource(document, requested, diagnostic);
        if (applied != 0) System.arraycopy(document, 0, pack, payload, length);
        return applied;
    }
}
