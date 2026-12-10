package org.driveclub.port;

import java.io.ByteArrayOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.InterruptedIOException;
import java.io.OutputStream;
import java.nio.ByteBuffer;
import java.nio.charset.CharacterCodingException;
import java.nio.charset.CodingErrorAction;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.LinkOption;
import java.nio.file.Path;
import java.nio.file.StandardOpenOption;
import java.security.MessageDigest;
import java.security.NoSuchAlgorithmException;
import java.util.ArrayList;
import java.util.Collections;
import java.util.Enumeration;
import java.util.HashSet;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.Set;
import java.util.zip.CRC32;
import java.util.zip.ZipEntry;
import java.util.zip.ZipFile;
import org.json.JSONException;
import org.json.JSONObject;

/** Standard AdrenoTools meta.json ZIPs, extracted as ordinary files in a private staging directory. */
final class DriverPackage {
    static final long MAX_ARCHIVE_BYTES = 128L * 1024 * 1024;
    static final long MAX_EXPANDED_BYTES = 512L * 1024 * 1024;
    static final long MAX_FILE_BYTES = 256L * 1024 * 1024;
    static final int MAX_ENTRIES = 256, MAX_METADATA_BYTES = 16384;
    static final String RECORD = ".driveclub-record.json", LEASE = ".driveclub-use.lock", REMOVED = ".driveclub-removed";

    static final class Metadata {
        final String name, description, author, packageVersion, vendor, driverVersion, libraryName;
        final boolean qualcommPackage;
        final int minApi;
        Metadata(JSONObject json, int currentApi) throws IOException {
            try {
                if (json.has("schemaVersion") && integer(json, "schemaVersion") != 1)
                    throw new IOException("Versão de meta.json não suportada");
                name = text(json, "name", 200, true);
                description = text(json, "description", 2048, false);
                author = text(json, "author", 200, false);
                packageVersion = text(json, "packageVersion", 100, false);
                vendor = text(json, "vendor", 100, false);
                driverVersion = text(json, "driverVersion", 200, false);
                String library = text(json, "libraryName", 200, true);
                String base = library.substring(library.lastIndexOf('/') + 1);
                qualcommPackage = vendor.equalsIgnoreCase("Qualcomm") ||
                        name.toLowerCase(Locale.ROOT).contains("qualcomm") || base.equals("vulkan.adreno.so");
                libraryName = qualcommPackage ? qualcommLibraryPath(safePath(library, false)) : library;
                if (!DriverElf.libraryName(libraryName) || !libraryName.endsWith(".so"))
                    throw new IOException("libraryName deve indicar uma biblioteca .so na raiz do pacote");
                minApi = integer(json, "minApi");
                if (minApi <= 0 || minApi > 10000) throw new IOException("minApi inválido no driver");
                if (minApi > currentApi) throw new IOException("Este driver requer Android API " + minApi + "; aparelho API " + currentApi);
            } catch (JSONException | ClassCastException e) { throw new IOException("Metadados inválidos no driver", e); }
        }
        JSONObject json() throws JSONException {
            return new JSONObject().put("schemaVersion", 1).put("name", name).put("description", description)
                    .put("author", author).put("packageVersion", packageVersion).put("vendor", vendor)
                    .put("driverVersion", driverVersion).put("libraryName", libraryName).put("minApi", minApi);
        }
    }

    private static String qualcommLibraryPath(String path) {
        int slash = path.lastIndexOf('/');
        if (slash < 0) return path;
        String filename = path.substring(slash + 1);
        if (!DriverElf.libraryName(filename)) return path;
        switch (path.substring(0, slash)) {
            case "lib64":
            case "lib64/hw":
            case "vendor/lib64":
            case "vendor/lib64/hw":
            case "arm64-v8a":
            case "lib/arm64-v8a":
                return filename;
            default:
                return path;
        }
    }
    static final class Info {
        final Metadata metadata;
        final String archiveSha256, librarySha256, id;
        final Map<String, String> files;
        final Map<String, String> originalLibraries;
        Info(Metadata metadata, String archiveSha256, Map<String, String> files) throws IOException {
            this(metadata, archiveSha256, files, Collections.emptyMap());
        }
        Info(Metadata metadata, String archiveSha256, Map<String, String> files,
             Map<String, String> originalLibraries) throws IOException {
            if (!digest(archiveSha256) || !digest(files.get(metadata.libraryName))) throw new IOException("Registro do driver inválido");
            if (originalLibraries.size() > 64) throw new IOException("Registro de preparação inválido");
            for (Map.Entry<String, String> original : originalLibraries.entrySet())
                if (!DriverElf.libraryName(original.getKey()) || !files.containsKey(original.getKey()) || !digest(original.getValue()))
                    throw new IOException("Registro de preparação inválido");
            this.metadata = metadata; this.archiveSha256 = archiveSha256;
            this.librarySha256 = files.get(metadata.libraryName); this.id = "import-" + archiveSha256;
            this.files = Collections.unmodifiableMap(new LinkedHashMap<>(files));
            this.originalLibraries = Collections.unmodifiableMap(new LinkedHashMap<>(originalLibraries));
        }
        byte[] record() throws IOException {
            try {
                JSONObject hashes = new JSONObject();
                for (Map.Entry<String, String> file : files.entrySet()) hashes.put(file.getKey(), file.getValue());
                JSONObject originals = new JSONObject();
                for (Map.Entry<String, String> file : originalLibraries.entrySet()) originals.put(file.getKey(), file.getValue());
                return new JSONObject().put("schemaVersion", 1).put("archiveSha256", archiveSha256)
                        .put("metadata", metadata.json()).put("files", hashes).put("originalLibraries", originals)
                        .toString(2).getBytes(StandardCharsets.UTF_8);
            } catch (JSONException e) { throw new IOException("Não foi possível registrar o driver", e); }
        }
    }
    private static int integer(JSONObject json, String key) throws JSONException, IOException {
        Object value = json.get(key);
        if (!(value instanceof Number) || ((Number) value).doubleValue() != ((Number) value).intValue())
            throw new IOException("Campo numérico inválido: " + key);
        return ((Number) value).intValue();
    }
    private static String text(JSONObject json, String key, int limit, boolean required) throws JSONException, IOException {
        Object raw = json.opt(key);
        if (raw == null || raw == JSONObject.NULL) {
            if (required) throw new IOException("Campo ausente no driver: " + key);
            return "";
        }
        if (!(raw instanceof String)) throw new IOException("Campo de texto inválido: " + key);
        String value = ((String) raw).trim();
        if (value.length() > limit || (required && value.isEmpty())) throw new IOException("Campo inválido no driver: " + key);
        for (int i = 0; i < value.length(); ++i) {
            char c = value.charAt(i);
            if ((c < 32 && c != '\n' && c != '\t') || c == 127) throw new IOException("Controle inválido no texto do driver");
        }
        return value.replace('\n', ' ').replace('\t', ' ').replace('\r', ' ');
    }
    private static JSONObject json(byte[] data) throws IOException {
        try {
            String text = StandardCharsets.UTF_8.newDecoder().onMalformedInput(CodingErrorAction.REPORT)
                    .onUnmappableCharacter(CodingErrorAction.REPORT).decode(ByteBuffer.wrap(data)).toString();
            return new JSONObject(text);
        } catch (JSONException | CharacterCodingException e) { throw new IOException("JSON UTF-8 inválido no driver", e); }
    }
    static String safePath(String value, boolean directory) throws IOException {
        if (value == null || value.isEmpty() || value.length() > 512 || value.charAt(0) == '/'
                || value.indexOf('\\') >= 0 || value.indexOf(':') >= 0) throw new IOException("Caminho inválido no ZIP do driver");
        String path = directory && value.endsWith("/") ? value.substring(0, value.length() - 1) : value;
        if (path.isEmpty()) throw new IOException("Caminho vazio no ZIP do driver");
        String[] parts = path.split("/", -1);
        if (parts.length > 16) throw new IOException("Pastas demais no ZIP do driver");
        for (String part : parts) {
            if (part.isEmpty() || part.equals(".") || part.equals("..") || part.startsWith(".driveclub-"))
                throw new IOException("Caminho reservado ou inseguro no ZIP do driver");
            for (int i = 0; i < part.length(); ++i) if (part.charAt(i) < 32 || part.charAt(i) == 127)
                throw new IOException("Nome de arquivo inválido no ZIP do driver");
        }
        return path;
    }
    static long copy(InputStream input, OutputStream output, long limit, CRC32 crc) throws IOException {
        byte[] bytes = new byte[65536]; long copied = 0; int count;
        while ((count = input.read(bytes)) != -1) {
            if (Thread.currentThread().isInterrupted()) throw new InterruptedIOException("Importação do driver cancelada");
            if (count > limit - copied) throw new IOException("O pacote do driver excede o limite de tamanho");
            output.write(bytes, 0, count); if (crc != null) crc.update(bytes, 0, count); copied += count;
        }
        return copied;
    }
    private static byte[] bytes(InputStream input, int limit) throws IOException {
        ByteArrayOutputStream output = new ByteArrayOutputStream(); copy(input, output, limit, null); return output.toByteArray();
    }
    static Info extract(Path archive, Path stage, int currentApi, Set<String> externalLibraries) throws IOException {
        if (Files.size(archive) > MAX_ARCHIVE_BYTES) throw new IOException("ZIP do driver maior que 128 MiB");
        String archiveHash = hash(archive);
        try (ZipFile zip = new ZipFile(archive.toFile())) {
            List<ZipEntry> entries = new ArrayList<>(); Set<String> names = new HashSet<>();
            ZipEntry metadataEntry = null; long declaredBytes = 0;
            Enumeration<? extends ZipEntry> listing = zip.entries();
            while (listing.hasMoreElements()) {
                ZipEntry entry = listing.nextElement();
                if (entries.size() >= MAX_ENTRIES) throw new IOException("O ZIP do driver contém arquivos demais");
                String name = safePath(entry.getName(), entry.isDirectory());
                if (!names.add(name.toLowerCase(Locale.ROOT))) throw new IOException("Entrada duplicada no ZIP do driver: " + name);
                if (entry.getSize() < 0 || entry.getSize() > MAX_FILE_BYTES
                        || entry.getSize() > MAX_EXPANDED_BYTES - declaredBytes)
                    throw new IOException("Tamanho inválido/excessivo no ZIP do driver");
                if (entry.isDirectory() && entry.getSize() != 0) throw new IOException("Diretório com conteúdo no ZIP do driver");
                declaredBytes += entry.getSize(); entries.add(entry);
                if (!entry.isDirectory() && (name.equals("meta.json") || name.endsWith("/meta.json"))) {
                    if (metadataEntry != null) throw new IOException("O ZIP deve conter apenas um meta.json");
                    metadataEntry = entry;
                }
            }
            if (metadataEntry == null || metadataEntry.getSize() > MAX_METADATA_BYTES) throw new IOException("meta.json ausente ou excessivo");
            String metaName = metadataEntry.getName();
            String prefix = metaName.substring(0, metaName.length() - "meta.json".length());
            Metadata metadata;
            try (InputStream input = zip.getInputStream(metadataEntry)) { metadata = new Metadata(json(bytes(input, MAX_METADATA_BYTES)), currentApi); }
            Map<String, String> hashes = new LinkedHashMap<>(); long expanded = 0;
            for (ZipEntry entry : entries) {
                String raw = safePath(entry.getName(), entry.isDirectory());
                if (!prefix.isEmpty() && entry.isDirectory() && prefix.startsWith(raw + "/")) continue;
                if (!raw.startsWith(prefix)) throw new IOException("Todos os arquivos devem estar na mesma raiz de meta.json");
                String relative = safePath(raw.substring(prefix.length()), entry.isDirectory());
                if (metadata.qualcommPackage && !entry.isDirectory()) {
                    relative = qualcommLibraryPath(relative);
                }
                Path destination = stage.resolve(relative).normalize();
                if (!destination.startsWith(stage)) throw new IOException("Caminho fora da instalação do driver");
                if (entry.isDirectory()) { Files.createDirectories(destination); continue; }
                Files.createDirectories(destination.getParent());
                CRC32 crc = new CRC32(); long size;
                try (InputStream input = zip.getInputStream(entry);
                     OutputStream output = Files.newOutputStream(destination, StandardOpenOption.CREATE_NEW)) {
                    size = copy(input, output, Math.min(MAX_FILE_BYTES, MAX_EXPANDED_BYTES - expanded), crc);
                }
                if (size != entry.getSize() || crc.getValue() != entry.getCrc()) throw new IOException("Entrada corrompida no ZIP do driver: " + relative);
                expanded += size; hashes.put(relative, hash(destination));
            }
            if (!hashes.containsKey(metadata.libraryName)) throw new IOException("Biblioteca indicada por meta.json não encontrada");
            Set<String> libraries = new HashSet<>();
            for (String name : hashes.keySet()) {
                String base = name.substring(name.lastIndexOf('/') + 1);
                if (DriverElf.libraryName(base)) {
                    if (!base.equals(name)) throw new IOException("As bibliotecas .so devem estar junto de meta.json");
                    libraries.add(name);
                }
            }
            if (libraries.size() > 64) throw new IOException("Bibliotecas demais no driver");
            Map<String, String> originals = new LinkedHashMap<>();
            for (String name : libraries) {
                DriverElf.Info elf = DriverElf.prepare(stage.resolve(name), name.equals(metadata.libraryName));
                for (String needed : elf.needed) if (!libraries.contains(needed) && !externalLibraries.contains(needed))
                    throw new IOException("Dependência ausente no pacote/aparelho: " + needed + " (" + name + ")");
                if (elf.normalizedSearchPaths != 0) {
                    originals.put(name, hashes.get(name));
                    hashes.put(name, hash(stage.resolve(name)));
                }
            }
            Info info = new Info(metadata, archiveHash, hashes, originals);
            Files.write(stage.resolve(RECORD), info.record(), StandardOpenOption.CREATE_NEW);
            Files.createFile(stage.resolve(LEASE));
            return info;
        } catch (IllegalArgumentException e) { throw new IOException("ZIP do driver inválido", e); }
    }
    static Info read(Path directory) throws IOException {
        Path record = directory.resolve(RECORD);
        if (!Files.isRegularFile(record, LinkOption.NOFOLLOW_LINKS) || Files.size(record) > 256 * 1024)
            throw new IOException("Registro do driver ausente/inválido");
        try {
            JSONObject value = json(Files.readAllBytes(record));
            if (integer(value, "schemaVersion") != 1) throw new IOException("Registro de driver não suportado");
            Metadata metadata = new Metadata(value.getJSONObject("metadata"), Integer.MAX_VALUE);
            JSONObject files = value.getJSONObject("files");
            if (files.length() == 0 || files.length() > MAX_ENTRIES) throw new IOException("Registro de arquivos inválido");
            Map<String, String> hashes = new LinkedHashMap<>(); java.util.Iterator<String> keys = files.keys();
            while (keys.hasNext()) {
                String key = keys.next(); safePath(key, false); String hash = files.getString(key);
                if (!digest(hash)) throw new IOException("Hash inválido no registro do driver");
                hashes.put(key, hash);
            }
            Map<String, String> originals = new LinkedHashMap<>();
            if (value.has("originalLibraries")) {
                JSONObject source = value.getJSONObject("originalLibraries");
                if (source.length() > 64) throw new IOException("Registro de preparação inválido");
                java.util.Iterator<String> originalKeys = source.keys();
                while (originalKeys.hasNext()) {
                    String key = originalKeys.next(); originals.put(key, source.getString(key));
                }
            }
            Info info = new Info(metadata, value.getString("archiveSha256"), hashes, originals);
            if (!directory.getFileName().toString().equals(info.id)) throw new IOException("Identidade da instalação não corresponde ao pacote");
            return info;
        } catch (JSONException e) { throw new IOException("Registro do driver inválido", e); }
    }
    static void verify(Path directory, Info info) throws IOException {
        for (Map.Entry<String, String> file : info.files.entrySet()) {
            Path path = directory.resolve(file.getKey());
            if (!Files.isRegularFile(path, LinkOption.NOFOLLOW_LINKS) || !file.getValue().equals(hash(path)))
                throw new IOException("A instalação do driver foi alterada ou está incompleta: " + file.getKey());
        }
    }
    private static boolean digest(String value) { return value != null && value.matches("[a-f0-9]{64}"); }
    static String hash(Path path) throws IOException {
        try {
            MessageDigest digest = MessageDigest.getInstance("SHA-256");
            try (InputStream input = Files.newInputStream(path)) {
                byte[] bytes = new byte[65536]; int count;
                while ((count = input.read(bytes)) != -1) {
                    if (Thread.currentThread().isInterrupted()) throw new InterruptedIOException("Verificação do driver cancelada");
                    digest.update(bytes, 0, count);
                }
            }
            StringBuilder result = new StringBuilder(64);
            for (byte b : digest.digest()) result.append(String.format(Locale.ROOT, "%02x", b & 255));
            return result.toString();
        } catch (NoSuchAlgorithmException e) { throw new IOException(e); }
    }
}
