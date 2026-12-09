package org.driveclub.port;

import java.io.ByteArrayInputStream;
import java.io.ByteArrayOutputStream;
import java.io.FileNotFoundException;
import java.io.IOException;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.channels.FileChannel;
import java.nio.charset.StandardCharsets;
import java.util.Arrays;
import java.util.Locale;
import javax.xml.parsers.DocumentBuilderFactory;
import javax.xml.transform.OutputKeys;
import javax.xml.transform.Transformer;
import javax.xml.transform.TransformerFactory;
import javax.xml.transform.dom.DOMSource;
import javax.xml.transform.stream.StreamResult;
import org.w3c.dom.Element;
import org.w3c.dom.Node;

final class ArchiveQuality {
    static final String PACK = "global.rpk";
    static final int DISTANT_CASTERS = 1, MIRROR_LOD = 2, DISTANT_FILTER = 4, LOCAL_SPOTS = 8;
    private static final int MAX_PACK = 64 << 20;

    interface OpenFile { FileChannel open(String name) throws IOException; }

    static byte[] readPack(OpenFile files) throws IOException {
        try (FileChannel loose = files.open(PACK)) {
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
        long location = index.getLong(record);
        int size = bounded(index.getInt(record + 8), MAX_PACK);
        int volumeBits = index.getLong(8) <= (1408492800L + 11644473600L) * 10000000L ? 8 : 16;
        int volume = (int) (location & ((1L << volumeBits) - 1));
        try (FileChannel file = files.open(String.format(Locale.ROOT, "game%03d.dat", volume))) {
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

    // Edit a single embedded document in place. Its byte count must be constant
    // because the game's resource pack records every resource offset and size.
    static int apply(byte[] pack, int requested) throws IOException {
        byte[] open = "<ViewportQuality>".getBytes(StandardCharsets.US_ASCII);
        byte[] close = "</ViewportQuality>".getBytes(StandardCharsets.US_ASCII);
        int start = find(pack, open, 0);
        int end = start < 0 ? -1 : find(pack, close, start + open.length);
        if (end < 0) throw invalid("ViewportQuality ausente");
        int length = end + close.length - start;
        if (length > 4 << 20) throw invalid("ViewportQuality excede o limite");

        try {
            DocumentBuilderFactory factory = DocumentBuilderFactory.newInstance();
            factory.setExpandEntityReferences(false);
            factory.setIgnoringComments(true);
            // Android's native DOM factory does not implement the SAX feature
            // URIs accepted by desktop Xerces. Reject external entity requests
            // through the portable DocumentBuilder API instead.
            javax.xml.parsers.DocumentBuilder builder = factory.newDocumentBuilder();
            builder.setEntityResolver((publicId, systemId) -> {
                throw new org.xml.sax.SAXException("Entidade externa não permitida");
            });
            Element root = builder.parse(new ByteArrayInputStream(pack, start, length))
                    .getDocumentElement();
            Element defaults = namedChild(root, "Configuration", "default");
            if (defaults == null) throw invalid("configuração padrão ausente");
            int applied = 0;
            for (Element config = firstElement(root); config != null; config = nextElement(config)) {
                if (!config.getTagName().equals("Configuration")) continue;
                String name = config.getAttribute("name");
                boolean race = name.equals("OnePlayer2D") || name.equals("OnePlayer2DInCar");
                boolean mirror = name.equals("RearView") || name.equals("RearViewTunnel") ||
                        name.equals("RearViewMirror");
                if ((requested & DISTANT_CASTERS) != 0 && (config == defaults || race) &&
                        tuneTags(config, defaults, "shadowCullThreshold", true)) applied |= DISTANT_CASTERS;
                if ((requested & MIRROR_LOD) != 0 && mirror &&
                        tuneTags(config, defaults, "lodBias", false)) applied |= MIRROR_LOD;
                if ((requested & DISTANT_FILTER) != 0 && (config == defaults || race) &&
                        lowerDistantFilter(config)) applied |= DISTANT_FILTER;
                if ((requested & LOCAL_SPOTS) != 0 && (config == defaults || race) &&
                        capSpots(config)) applied |= LOCAL_SPOTS;
            }
            if (applied == 0) return 0;

            removeWhitespace(root);
            Transformer formatter = TransformerFactory.newInstance().newTransformer();
            formatter.setOutputProperty(OutputKeys.OMIT_XML_DECLARATION, "yes");
            formatter.setOutputProperty(OutputKeys.INDENT, "no");
            ByteArrayOutputStream buffer = new ByteArrayOutputStream(length);
            formatter.transform(new DOMSource(root), new StreamResult(buffer));
            byte[] changed = buffer.toByteArray();
            int closeAt = changed.length - close.length;
            if (changed.length > length || closeAt < 0 ||
                    find(changed, close, closeAt) != closeAt) throw invalid("edições excedem o espaço do recurso");
            System.arraycopy(changed, 0, pack, start, closeAt);
            Arrays.fill(pack, start + closeAt, end, (byte) ' ');
            System.arraycopy(close, 0, pack, end, close.length);
            return applied;
        } catch (IOException e) {
            throw e;
        } catch (Exception e) {
            throw new IOException("Qualidade da corrida: não foi possível editar ViewportQuality", e);
        }
    }

    private static boolean tuneTags(Element config, Element defaults, String attribute, boolean shadows) {
        boolean changed = false;
        for (String name : new String[]{"static_objects", "ground", "transient"}) {
            Element tag = namedChild(config, "SolQualityTag", name);
            Element settings = tag == null ? null : child(tag, "Settings");
            Element inherited = namedChild(defaults, "SolQualityTag", name);
            Element fallback = inherited == null ? null : child(inherited, "Settings");
            // Existing settings may cite the default tag. Never create an unknown tag
            // on an inherited view, because the game's parser expects a parent entry.
            Element source = settings != null && settings.hasAttribute(attribute) ? settings : fallback;
            if (source == null || !source.hasAttribute(attribute)) continue;
            if (shadows && source != settings) continue; // The default adjustment is inherited already.
            final float original;
            try { original = Float.parseFloat(source.getAttribute(attribute)); }
            catch (NumberFormatException e) { continue; }
            if (!Float.isFinite(original) || (shadows && (original <= 0 || original > 0.1f))) continue;
            if (settings == null) {
                if (tag == null) {
                    tag = config.getOwnerDocument().createElement("SolQualityTag");
                    tag.setAttribute("name", name);
                    config.appendChild(tag);
                }
                settings = config.getOwnerDocument().createElement("Settings");
                tag.appendChild(settings);
            }
            settings.setAttribute(attribute, Float.toString(shadows ? original * 1.25f : original + 0.5f));
            changed = true;
        }
        return changed;
    }

    private static boolean lowerDistantFilter(Element config) {
        boolean changed = false;
        for (Element node = firstElement(config); node != null; node = nextElement(node)) {
            if (!node.getTagName().equals("ShadowSplit") ||
                    !node.getAttribute("split").matches("[123]")) continue;
            if (node.getAttribute("numLookups").matches("8|16|32")) {
                node.setAttribute("numLookups", "4");
                changed = true;
            }
        }
        return changed;
    }

    private static boolean capSpots(Element config) {
        Element lighting = child(config, "Lighting");
        if (lighting == null) return false;
        int limit;
        try { limit = Integer.parseInt(lighting.getAttribute("maxShadowCastingSpots")); }
        catch (NumberFormatException e) { return false; }
        if (limit < 5 || limit > 128) return false;
        lighting.setAttribute("maxShadowCastingSpots", Integer.toString(Math.max(4, limit - limit / 4)));
        return true;
    }

    private static Element child(Element parent, String type) {
        for (Element n = firstElement(parent); n != null; n = nextElement(n))
            if (n.getTagName().equals(type)) return n;
        return null;
    }

    private static Element namedChild(Element parent, String type, String name) {
        for (Element n = firstElement(parent); n != null; n = nextElement(n))
            if (n.getTagName().equals(type) && n.getAttribute("name").equals(name)) return n;
        return null;
    }

    private static Element firstElement(Node parent) { return elementOrNext(parent.getFirstChild()); }
    private static Element nextElement(Node node) { return elementOrNext(node.getNextSibling()); }

    private static Element elementOrNext(Node node) {
        for (; node != null; node = node.getNextSibling()) if (node instanceof Element) return (Element) node;
        return null;
    }

    private static void removeWhitespace(Node parent) {
        for (Node n = parent.getFirstChild(); n != null; ) {
            Node next = n.getNextSibling();
            if (n.getNodeType() == Node.TEXT_NODE && n.getNodeValue().trim().isEmpty()) parent.removeChild(n);
            else if (n instanceof Element) removeWhitespace(n);
            n = next;
        }
    }

    private static int find(byte[] haystack, byte[] needle, int at) {
        outer: for (int i = at; i <= haystack.length - needle.length; i++) {
            for (int j = 0; j < needle.length; j++) if (haystack[i + j] != needle[j]) continue outer;
            return i;
        }
        return -1;
    }
}
