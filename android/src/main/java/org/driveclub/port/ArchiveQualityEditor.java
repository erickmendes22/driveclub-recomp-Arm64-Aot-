package org.driveclub.port;

import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.util.ArrayDeque;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Comparator;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;
import java.util.regex.Matcher;
import java.util.regex.Pattern;
import java.math.BigDecimal;

/** Byte-preserving editor for the embedded viewport-quality resource. No XML reserialization. */
final class ArchiveQualityEditor {
    private static final String OPEN = "<ViewportQuality>", CLOSE = "</ViewportQuality>";
    private static final Pattern ATTR = Pattern.compile("([A-Za-z_][A-Za-z0-9_.:-]*)\\s*=\\s*(['\"])(.*?)\\2", Pattern.DOTALL);
    private static final String[] TAGS = {"static_objects", "ground", "transient"};
    private static final class Edit {
        final int from, to; final String value;
        Edit(int from, int to, String value) { this.from = from; this.to = to; this.value = value; }
    }
    private static final class Attr {
        final int from, to; final String value;
        Attr(int from, int to, String value) { this.from = from; this.to = to; this.value = value; }
    }
    private static final class Tag {
        final String name; final int insert; final boolean empty;
        int close;
        final List<Tag> children = new ArrayList<>();
        final Map<String, Attr> attrs = new LinkedHashMap<>();
        Tag(String name, int insert, boolean empty) { this.name = name; this.insert = insert; this.empty = empty; this.close = insert; }
        String value(String name) { Attr a = attrs.get(name); return a == null ? "" : a.value; }
        Tag child(String type, String name) {
            for (Tag t : children) if (t.name.equals(type) && (name == null || t.value("name").equals(name))) return t;
            return null;
        }
    }
    private static final class Document {
        Tag root;
        final List<Edit> padding = new ArrayList<>();
    }
    private static IOException invalid(String detail) { return new IOException("Qualidade da corrida: " + detail); }
    private static int tagEnd(String s, int start) throws IOException {
        char quote = 0;
        for (int i = start + 1; i < s.length(); ++i) {
            char c = s.charAt(i);
            if (quote != 0) { if (c == quote) quote = 0; }
            else if (c == '\'' || c == '"') quote = c;
            else if (c == '>') return i;
        }
        throw invalid("tag não terminada na posição " + start);
    }
    private static Document parse(String s) throws IOException {
        Document doc = new Document();
        ArrayDeque<Tag> stack = new ArrayDeque<>();
        int at = 0;
        while (at < s.length()) {
            int start = s.indexOf('<', at);
            if (start < 0) break;
            if (start > at && s.substring(at, start).trim().isEmpty()) doc.padding.add(new Edit(at, start, ""));
            String terminal = s.startsWith("<!--", start) ? "-->" : s.startsWith("<![CDATA[", start) ? "]]>" : s.startsWith("<?", start) ? "?>" : null;
            if (terminal != null) {
                int end = s.indexOf(terminal, start + 2);
                if (end < 0) throw invalid("comentário ou declaração não terminada");
                at = end + terminal.length();
                if (terminal.equals("-->")) doc.padding.add(new Edit(start, at, ""));
                continue;
            }
            if (s.startsWith("<!", start)) throw invalid("declaração não suportada");
            int end = tagEnd(s, start), first = start + 1;
            boolean closing = s.charAt(first) == '/';
            if (closing) ++first;
            int nameEnd = first;
            while (nameEnd < end && !Character.isWhitespace(s.charAt(nameEnd)) && s.charAt(nameEnd) != '/') ++nameEnd;
            String name = s.substring(first, nameEnd);
            if (name.isEmpty()) throw invalid("tag sem nome");
            if (closing) {
                if (stack.isEmpty() || !stack.peek().name.equals(name)) throw invalid("fechamento inesperado: " + name);
                stack.pop().close = start;
            } else {
                int before = end - 1;
                while (before >= nameEnd && Character.isWhitespace(s.charAt(before))) --before;
                boolean empty = before >= nameEnd && s.charAt(before) == '/';
                Tag tag = new Tag(name, empty ? before : end, empty);
                Matcher attrs = ATTR.matcher(s);
                attrs.region(nameEnd, tag.insert);
                int previous = nameEnd;
                while (attrs.find()) {
                    if (!s.substring(previous, attrs.start()).trim().isEmpty()) throw invalid("atributo inválido em " + name);
                    if (tag.attrs.put(attrs.group(1), new Attr(attrs.start(3), attrs.end(3), attrs.group(3))) != null)
                        throw invalid("atributo duplicado em " + name);
                    previous = attrs.end();
                }
                if (!s.substring(previous, tag.insert).trim().isEmpty()) throw invalid("atributo inválido em " + name);
                if (stack.isEmpty()) {
                    if (doc.root != null) throw invalid("mais de uma raiz");
                    doc.root = tag;
                } else stack.peek().children.add(tag);
                if (!empty) stack.push(tag);
            }
            at = end + 1;
        }
        if (!stack.isEmpty() || doc.root == null || !doc.root.name.equals("ViewportQuality")) throw invalid("estrutura ViewportQuality incompleta");
        return doc;
    }
    private static void set(Tag tag, String name, String value, List<Edit> edits) {
        Attr old = tag.attrs.get(name);
        if (old == null) edits.add(new Edit(tag.insert, tag.insert, " " + name + "=\"" + value + "\""));
        else if (!old.value.equals(value)) edits.add(new Edit(old.from, old.to, value));
    }
    private static void append(Tag parent, String child, List<Edit> edits) {
        if (!parent.empty) edits.add(new Edit(parent.close, parent.close, child));
        else edits.add(new Edit(parent.insert, parent.insert + 1, ">" + child + "</" + parent.name));
    }
    private static String tuned(String old, boolean shadow) {
        try {
            BigDecimal n = new BigDecimal(old.trim());
            if (n.precision() > 32 || Math.abs((long)n.scale()) > 32) return null;
            if (shadow && (n.signum() <= 0 || n.compareTo(new BigDecimal("0.1")) > 0)) return null;
            if (!shadow && n.abs().compareTo(BigDecimal.TEN) > 0) return null;
            return (shadow ? n.multiply(new BigDecimal("1.25")) : n.add(new BigDecimal("0.5"))).stripTrailingZeros().toPlainString();
        } catch (NumberFormatException e) { return null; }
    }
    private static Tag inherited(Document doc, Tag config, String tag, String attr) {
        String parent = config.value("parent");
        for (int i = 0; i < 16 && !parent.isEmpty(); ++i) {
            Tag next = doc.root.child("Configuration", parent);
            if (next == null || next == config) return null;
            Tag t = next.child("SolQualityTag", tag);
            Tag settings = t == null ? null : t.child("Settings", null);
            if (settings != null && settings.attrs.containsKey(attr)) return settings;
            parent = next.value("parent");
        }
        return null;
    }
    private static void tune(Document doc, Tag config, boolean shadow, List<Edit> edits) {
        String attr = shadow ? "shadowCullThreshold" : "lodBias";
        StringBuilder missing = new StringBuilder();
        for (String name : TAGS) {
            Tag tag = config.child("SolQualityTag", name);
            Tag settings = tag == null ? null : tag.child("Settings", null);
            Tag source = settings != null && settings.attrs.containsKey(attr) ? settings : shadow ? null : inherited(doc, config, name, attr);
            if (source == null) continue;
            String value = tuned(source.value(attr), shadow);
            if (value == null) continue;
            if (settings != null) set(settings, attr, value, edits);
            else if (tag != null) append(tag, "<Settings " + attr + "=\"" + value + "\"/>", edits);
            else missing.append("<SolQualityTag name=\"").append(name).append("\"><Settings ").append(attr).append("=\"").append(value).append("\"/></SolQualityTag>");
        }
        if (missing.length() != 0) append(config, missing.toString(), edits);
    }
    private static String editOne(String original, int patch) throws IOException {
        Document doc = parse(original);
        if (doc.root.child("Configuration", "default") == null) throw invalid("configuração padrão ausente");
        List<Edit> edits = new ArrayList<>();
        for (Tag config : doc.root.children) {
            if (!config.name.equals("Configuration")) continue;
            String name = config.value("name");
            boolean race = name.equals("default") || name.equals("OnePlayer2D") || name.equals("OnePlayer2DInCar");
            boolean mirror = name.equals("RearView") || name.equals("RearViewTunnel") || name.equals("RearViewMirror");
            if (patch == 1 && race) tune(doc, config, true, edits);
            else if (patch == 2 && mirror) tune(doc, config, false, edits);
            else if (patch == 4 && race) {
                for (Tag t : config.children) if (t.name.equals("ShadowSplit") && t.value("split").matches("[123]") && t.value("numLookups").matches("8|16|32")) set(t, "numLookups", "4", edits);
            } else if (patch == 8 && race) {
                Tag lighting = config.child("Lighting", null);
                if (lighting != null) try {
                    int n = Integer.parseInt(lighting.value("maxShadowCastingSpots"));
                    if (n >= 5 && n <= 128) set(lighting, "maxShadowCastingSpots", Integer.toString(Math.max(4, n - n / 4)), edits);
                } catch (NumberFormatException ignored) {}
            }
        }
        if (edits.isEmpty()) return original;
        int growth = 0;
        for (Edit e : edits) growth += e.value.length() - (e.to - e.from);
        for (Edit gap : doc.padding) {
            if (growth <= 0) break;
            boolean overlaps = false;
            for (Edit e : edits) if (e.from >= gap.from && e.from < gap.to || e.to > gap.from && e.to <= gap.to) { overlaps = true; break; }
            if (!overlaps) { edits.add(gap); growth -= gap.to - gap.from; }
        }
        if (growth > 0) return original; // independent patches; never move resource offsets
        edits.sort(Comparator.comparingInt((Edit e) -> e.from).thenComparingInt(e -> e.to));
        StringBuilder out = new StringBuilder(original.length());
        int at = 0;
        for (Edit e : edits) {
            if (e.from < at) throw invalid("edições sobrepostas");
            out.append(original, at, e.from).append(e.value);
            at = e.to;
        }
        out.append(original, at, original.length());
        int pad = original.length() - out.length();
        if (pad < 0 || !out.toString().endsWith(CLOSE)) throw invalid("tamanho inválido após edição");
        char[] spaces = new char[pad];
        Arrays.fill(spaces, ' ');
        out.insert(out.length() - CLOSE.length(), new String(spaces));
        String changed = out.toString();
        parse(changed);
        return changed;
    }
    private static int find(byte[] bytes, String marker, int from) {
        outer: for (int i = from; i <= bytes.length - marker.length(); ++i) {
            for (int j = 0; j < marker.length(); ++j) if (bytes[i + j] != marker.charAt(j)) continue outer;
            return i;
        }
        return -1;
    }
    static int apply(byte[] pack, int requested) throws IOException {
        // ISO-8859-1 maps every byte to one char. Only allocate the embedded document.
        int start = find(pack, OPEN, 0), end = start < 0 ? -1 : find(pack, CLOSE, start + OPEN.length());
        if (end < 0) throw invalid("ViewportQuality ausente");
        int length = end + CLOSE.length() - start;
        if (length > 4 << 20) throw invalid("ViewportQuality excede o limite");
        String document = new String(pack, start, length, StandardCharsets.ISO_8859_1);
        int applied = 0;
        for (int patch = 1; patch <= 8; patch <<= 1) {
            if ((requested & patch) == 0) continue;
            String changed = editOne(document, patch);
            if (!changed.equals(document)) { applied |= patch; document = changed; }
        }
        if (applied != 0) System.arraycopy(document.getBytes(StandardCharsets.ISO_8859_1), 0, pack, start, length);
        return applied;
    }
}
