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
    private static final String OPEN = "<ViewportQuality>";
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
        boolean recovered;
        final List<Tag> children = new ArrayList<>();
        final Map<String, Attr> attrs = new LinkedHashMap<>();
        Tag(String name, int insert, boolean empty) { this.name = name; this.insert = insert; this.empty = empty; this.close = insert; }
        String value(String name) { Attr a = attrs.get(name); return a == null ? "" : a.value; }
        Tag child(String type, String name) {
            Tag found = null;
            for (Tag t : children) {
                if (!t.name.equals(type) || (name != null && !t.value("name").equals(name))) continue;
                if (found != null) return null; // ambiguous targets must not be edited
                found = t;
            }
            return found;
        }
    }
    private static final class Document {
        Tag root;
        final List<String> recovered = new ArrayList<>();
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
    private static String stackPath(ArrayDeque<Tag> stack) {
        StringBuilder path = new StringBuilder();
        for (Tag tag : stack) {
            if (path.length() > 240) break;
            if (path.length() != 0) path.append('/');
            path.append(tag.name);
        }
        return path.toString();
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
                // If a legacy resource has omitted end tags, recover only to
                // an explicitly named ancestor; do not rewrite its structure.
                // No XML tags are repaired in the actual resource.
                Tag matching = null;
                for (Tag node : stack) if (node.name.equals(name)) { matching = node; break; }
                if (matching == null) throw invalid("fechamento inesperado: " + name +
                        " em " + start + " pilha=" + stackPath(stack));
                while (stack.peek() != matching) {
                    Tag node = stack.pop();
                    node.recovered = true;
                    node.close = start;
                    doc.recovered.add(node.name + " antes de " + name);
                }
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
        if (old == null) {
            if (!tag.recovered) edits.add(new Edit(tag.insert, tag.insert, " " + name + "=\"" + value + "\""));
        }
        else if (!old.value.equals(value)) edits.add(new Edit(old.from, old.to, value));
    }
    private static void append(Tag parent, String child, List<Edit> edits) {
        if (parent.recovered) return; // no insertion into an implicitly closed container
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
    private static boolean hasNestedConfiguration(Tag node) {
        ArrayDeque<Tag> pending = new ArrayDeque<>(node.children);
        while (!pending.isEmpty()) {
            Tag child = pending.pop();
            if (child.name.equals("Configuration")) return true;
            pending.addAll(child.children);
        }
        return false;
    }

    private static String editOne(String original, int patch, java.util.function.Consumer<String> diagnostic) throws IOException {
        Document doc = parse(original);
        if (doc.root.child("Configuration", "default") == null) throw invalid("configuração padrão ausente ou ambígua");
        List<Edit> edits = new ArrayList<>();
        boolean foundTarget = false;
        for (Tag config : doc.root.children) {
            if (!config.name.equals("Configuration")) continue;
            // A nested Configuration is ambiguous in a damaged document:
            // never treat it as if it were a sibling or move its attributes.
            if (hasNestedConfiguration(config)) continue;
            String name = config.value("name");
            boolean race = name.equals("default") || name.equals("OnePlayer2D") || name.equals("OnePlayer2DInCar");
            boolean mirror = name.equals("RearView") || name.equals("RearViewTunnel") || name.equals("RearViewMirror");
            if (patch == 1 && race) tune(doc, config, true, edits);
            else if (patch == 2 && mirror) tune(doc, config, false, edits);
            else if (patch == 4 && race) {
                for (Tag split : config.children) {
                    if (!split.name.equals("ShadowSplit") || !split.value("split").matches("[123]")) continue;
                    if (config.children.stream().filter(t -> t.name.equals("ShadowSplit")
                            && t.value("split").equals(split.value("split"))).count() != 1) continue;
                    foundTarget = true;
                    // The PC implementation adds this attribute when the game uses its
                    // default filter on an existing far split. Keep the near split intact.
                    if (!split.attrs.containsKey("numLookups")
                            || split.value("numLookups").matches("(8|16|32)(\\.0+)?")) {
                        set(split, "numLookups", "4", edits);
                    }
                }
            } else if (patch == 8 && race) {
                Tag lighting = config.child("Lighting", null);
                if (lighting != null && lighting.attrs.containsKey("maxShadowCastingSpots")) try {
                    foundTarget = true;
                    int n = Integer.parseInt(lighting.value("maxShadowCastingSpots"));
                    if (n >= 5 && n <= 128) set(lighting, "maxShadowCastingSpots", Integer.toString(Math.max(4, n - n / 4)), edits);
                } catch (NumberFormatException ignored) {}
            }
        }
        if (edits.isEmpty()) {
            if (patch == 4 || patch == 8)
                diagnostic.accept("Patch " + patch + ": "
                        + (foundTarget ? "valor original fora do ajuste previsto" : "campo ausente nos perfis de corrida"));
            else diagnostic.accept("Patch " + patch + ": nenhum alvo confirmado");
            return original;
        }
        int growth = 0;
        for (Edit e : edits) growth += e.value.length() - (e.to - e.from);
        for (Edit gap : doc.padding) {
            if (growth <= 0) break;
            boolean overlaps = false;
            for (Edit e : edits) if (e.from >= gap.from && e.from < gap.to || e.to > gap.from && e.to <= gap.to) { overlaps = true; break; }
            if (!overlaps) { edits.add(gap); growth -= gap.to - gap.from; }
        }
        if (growth > 0) {
            diagnostic.accept("Patch " + patch + ": espaço insuficiente no recurso");
            return original;
        }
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
        int closing = out.lastIndexOf("</ViewportQuality");
        if (pad < 0 || closing < 0) throw invalid("tamanho inválido após edição");
        char[] spaces = new char[pad];
        Arrays.fill(spaces, ' ');
        out.insert(closing, new String(spaces));
        String changed = out.toString();
        if (!doc.recovered.equals(parse(changed).recovered))
            throw invalid("edição alterou a estrutura legada");
        return changed;
    }
    private static int find(byte[] bytes, String marker, int from) {
        outer: for (int i = from; i <= bytes.length - marker.length(); ++i) {
            for (int j = 0; j < marker.length(); ++j) if (bytes[i + j] != marker.charAt(j)) continue outer;
            return i;
        }
        return -1;
    }
    // Locate the actual closing root, not the first occurrence of its text.
    // A commented example, CDATA or a quoted attribute is not a root boundary.
    private static boolean isRootTag(String source, int start, int end, boolean closing) {
        String prefix = closing ? "</ViewportQuality" : "<ViewportQuality";
        int suffix = start + prefix.length();
        return suffix <= end && source.startsWith(prefix, start) &&
                (suffix == end || Character.isWhitespace(source.charAt(suffix)));
    }

    private static int rootEnd(String source, int from) throws IOException {
        int at = from, depth = 0;
        while (at < source.length()) {
            int start = source.indexOf('<', at);
            if (start < 0) break;
            String terminal = source.startsWith("<!--", start) ? "-->" :
                    source.startsWith("<![CDATA[", start) ? "]]>" :
                    source.startsWith("<?", start) ? "?>" : null;
            if (terminal != null) {
                int end = source.indexOf(terminal, start + 2);
                if (end < 0) throw invalid("declaração não terminada em " + start);
                at = end + terminal.length();
                continue;
            }
            int end = tagEnd(source, start);
            if (isRootTag(source, start, end, false)) ++depth;
            if (isRootTag(source, start, end, true) && --depth == 0) return end + 1;
            at = end + 1;
        }
        throw invalid("fechamento real ViewportQuality ausente");
    }

    static int apply(byte[] pack, int requested) throws IOException {
        return apply(pack, requested, ignored -> {});
    }

    static int apply(byte[] pack, int requested, java.util.function.Consumer<String> diagnostic) throws IOException {
        if (requested == 0) return 0;
        int selected = -1, candidates = 0;
        String document = null;
        Document parsed = null;
        IOException last = null;
        for (int start = find(pack, OPEN, 0); start >= 0; start = find(pack, OPEN, start + OPEN.length())) {
            if (selected >= 0 && start < selected + document.length()) continue;
            if (++candidates > 32) throw invalid("mais de 32 candidatos ViewportQuality");
            try {
                String tail = new String(pack, start, Math.min(pack.length - start, 4 << 20),
                        StandardCharsets.ISO_8859_1);
                String candidate = tail.substring(0, rootEnd(tail, 0));
                Document structure = parse(candidate);
                if (structure.root.child("Configuration", "default") == null)
                    throw invalid("configuração padrão ausente ou ambígua");
                if (selected >= 0) throw new IllegalStateException("recursos ViewportQuality ambíguos");
                selected = start;
                document = candidate;
                parsed = structure;
            } catch (IOException e) {
                last = e;
                diagnostic.accept("ViewportQuality candidato " + start + ": " + e.getMessage());
            } catch (IllegalStateException e) {
                throw invalid(e.getMessage());
            }
        }
        if (selected < 0) throw last != null ? last : invalid("ViewportQuality ausente");
        diagnostic.accept("ViewportQuality offset=" + selected + " bytes=" + document.length() +
                " candidatos=" + candidates + " recuperações=" + parsed.recovered.size() +
                " " + String.join(", ", parsed.recovered.subList(0, Math.min(8, parsed.recovered.size()))));
        return applyEdits(pack, selected, document, requested, diagnostic);
    }

    // The RPK table already identifies the resource. Accept its XML prolog
    // and compiler padding while avoiding matches in other pack entries.
    static int applyResource(byte[] resource, int requested,
                             java.util.function.Consumer<String> diagnostic) throws IOException {
        if (requested == 0) return 0;
        String source = new String(resource, StandardCharsets.ISO_8859_1);
        int start = source.startsWith("\u00ef\u00bb\u00bf") ? 3 : 0;
        for (;;) {
            while (start < source.length() && Character.isWhitespace(source.charAt(start))) ++start;
            String terminal = source.startsWith("<?", start) ? "?>" :
                    source.startsWith("<!--", start) ? "-->" : null;
            if (terminal == null) break;
            int end = source.indexOf(terminal, start + 2);
            if (end < 0) throw invalid("prólogo ViewportQuality incompleto");
            start = end + terminal.length();
        }
        if (start >= source.length() || source.charAt(start) != '<' ||
                !isRootTag(source, start, tagEnd(source, start), false))
            throw invalid("raiz ViewportQuality ausente no recurso indexado");
        int end = rootEnd(source, start);
        String document = source.substring(start, end);
        Document parsed = parse(document);
        if (parsed.root.child("Configuration", "default") == null)
            throw invalid("configuração padrão ausente ou ambígua");
        diagnostic.accept("ViewportQuality offset=" + start + " bytes=" + document.length() +
                " recuperações=" + parsed.recovered.size() + " " +
                String.join(", ", parsed.recovered.subList(0, Math.min(8, parsed.recovered.size()))));
        return applyEdits(resource, start, document, requested, diagnostic);
    }

    private static int applyEdits(byte[] pack, int selected, String document, int requested,
                                  java.util.function.Consumer<String> diagnostic) {
        int length = document.length(), applied = 0;
        for (int patch = 1; patch <= 8; patch <<= 1) {
            if ((requested & patch) == 0) continue;
            try {
                String changed = editOne(document, patch, diagnostic);
                if (!changed.equals(document)) {
                    applied |= patch;
                    document = changed;
                }
            } catch (IOException e) {
                diagnostic.accept("Patch " + patch + ": " + e.getMessage());
            }
        }
        if (applied != 0) System.arraycopy(document.getBytes(StandardCharsets.ISO_8859_1), 0, pack, selected, length);
        return applied;
    }
}
