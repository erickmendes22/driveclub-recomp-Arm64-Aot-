package org.driveclub.port;

import android.content.Context;
import android.net.Uri;
import android.os.Build;
import java.io.ByteArrayOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.StandardCopyOption;
import java.nio.file.StandardOpenOption;
import java.util.ArrayList;
import java.util.Collections;
import java.util.HashMap;
import java.util.HashSet;
import java.util.List;
import java.util.Map;
import java.util.Set;
import java.util.concurrent.ConcurrentHashMap;
import java.util.stream.Stream;
import java.util.zip.ZipFile;
import org.json.JSONException;
import org.json.JSONObject;

/** Bundled and user-imported drivers, configured through the same Vulkan dispatch in each process. */
final class DriverManager {
    static final String TURNIP = DriverStorage.BUNDLED, SYSTEM = DriverStorage.SYSTEM;
    static final String TURNIP_LABEL = "Turnip Gen8 V39-patched";
    private static final String ASSET = "drivers/turnip-gen8-v39-patched/driver.zip";
    private static final String LIBRARY = "libvulkan_freedreno.so";
    private static final String ZIP_SHA = "bd457b30f195cf93a334b5302c221b1b5cb59c79c485935decf95d560a38c8a2";
    private static final String LIBRARY_SHA = "2db3c4601bc3f046596f86d9d189cb5cad693812f8c8c55fe1817ec90ea879ac";
    // Native handles are retained by vulkan_driver.cpp. Keep their packaged dependencies
    // for the same process lifetime, including a failed native initialization attempt.
    private static final Map<Path, DriverStorage.Lease> loadedDrivers = new HashMap<>();
    private static final Set<String> selectionErrors = ConcurrentHashMap.newKeySet();

    static final class Driver {
        final String id, name, description, author, version, libraryName, archiveSha256, librarySha256;
        final String unavailableReason;
        final int minApi;
        final boolean imported, available;
        Driver(String id, String name, String description, String author, String version, String libraryName,
               String archiveSha256, String librarySha256, int minApi, boolean imported, String error) {
            this.id = id; this.name = name; this.description = description; this.author = author;
            this.version = version; this.libraryName = libraryName; this.archiveSha256 = archiveSha256;
            this.librarySha256 = librarySha256; this.minApi = minApi; this.imported = imported;
            this.unavailableReason = !error.isEmpty() ? error
                    : !SYSTEM.equals(id) && !BuildConfig.GAME_RUNTIME ? "Drivers personalizados requerem a versão ARM64"
                    : minApi > Build.VERSION.SDK_INT ? "Requer Android API " + minApi : "";
            this.available = unavailableReason.isEmpty();
        }
        private Driver(DriverPackage.Info info) {
            this(info.id, info.metadata.name, info.metadata.description, info.metadata.author,
                    info.metadata.driverVersion.isEmpty() ? info.metadata.packageVersion : info.metadata.driverVersion
                            + (info.metadata.packageVersion.isEmpty() ? "" : " · pacote " + info.metadata.packageVersion),
                    info.metadata.libraryName, info.archiveSha256, info.librarySha256, info.metadata.minApi, true, "");
        }
    }
    private static native String configureNative(String nativeLibraryDir, String driverDir,
                                                  String libraryName, String temporaryDir);
    private static String fallback() { return BuildConfig.GAME_RUNTIME ? TURNIP : SYSTEM; }
    private static DriverStorage storage(Context context, boolean importing) {
        return new DriverStorage(context.getNoBackupFilesDir().toPath().resolve("graphics-drivers"),
                Build.VERSION.SDK_INT, fallback(),
                context.getSharedPreferences("graphics-driver", Context.MODE_PRIVATE).getString("selected", fallback()),
                importing ? externalLibraries(context) : Collections.emptySet());
    }
    private static Set<String> externalLibraries(Context context) {
        Set<String> names = new HashSet<>();
        for (String directory : new String[]{context.getApplicationInfo().nativeLibraryDir,
                "/system/lib64", "/system_ext/lib64", "/vendor/lib64", "/vendor/lib64/hw", "/odm/lib64",
                "/apex/com.android.runtime/lib64/bionic"}) {
            if (directory == null) continue;
            Path path = java.nio.file.Paths.get(directory);
            if (!Files.isDirectory(path)) continue;
            try (Stream<Path> files = Files.list(path)) {
                files.filter(Files::isRegularFile).forEach(file -> names.add(file.getFileName().toString()));
            } catch (IOException ignored) { /* A missing dependency gets an explicit import/load error. */ }
        }
        return names;
    }
    static String selected(Context context) {
        try { return storage(context, false).selected(); }
        catch (IOException error) {
            if (selectionErrors.add(context.getNoBackupFilesDir().getAbsolutePath()))
                new PortLog(context).write("Driver", "Seleção ilegível; usando padrão: " + error.getMessage());
            return fallback();
        }
    }
    /** Kept for callers compiled with the original two-choice API. */
    static String label(String choice) {
        return SYSTEM.equals(choice) ? "Driver do sistema" : TURNIP.equals(choice) ? TURNIP_LABEL : "Driver importado";
    }
    static String label(Context context, String choice) {
        if (SYSTEM.equals(choice)) return context.getString(R.string.system_driver);
        if (!DriverStorage.imported(choice)) return label(choice);
        try { return storage(context, false).read(choice).metadata.name; }
        catch (IOException error) { return context.getString(R.string.driver_imported_unavailable); }
    }
    static List<Driver> list(Context context) throws IOException {
        List<Driver> result = new ArrayList<>();
        result.add(new Driver(TURNIP, TURNIP_LABEL, context.getString(R.string.driver_bundled), "StevenMXZ", "V39-patched",
                LIBRARY, ZIP_SHA, LIBRARY_SHA, 28, false, ""));
        result.add(new Driver(SYSTEM, context.getString(R.string.system_driver), context.getString(R.string.driver_device), "", "", "", "", "", 0, false, ""));
        List<Driver> imported = new ArrayList<>();
        for (DriverStorage.Installed item : storage(context, false).list()) {
            imported.add(item.info != null ? new Driver(item.info)
                    : new Driver(item.id, context.getString(R.string.driver_imported_incomplete), "", "", "", "", "", "", 0, true, item.error));
        }
        imported.sort((a, b) -> a.name.compareToIgnoreCase(b.name)); result.addAll(imported);
        return Collections.unmodifiableList(result);
    }
    static Driver importDriver(Context context, Uri source, PortLog log) throws IOException {
        if (source == null) throw new IOException("Selecione um ZIP de driver");
        try (InputStream input = context.getContentResolver().openInputStream(source)) {
            if (input == null) throw new IOException("Não foi possível abrir o ZIP selecionado");
            DriverPackage.Info info = storage(context, true).install(input);
            log.write("Driver", "Importado: " + info.metadata.name + " · id=" + info.id
                    + " · ZIP SHA-256 " + info.archiveSha256 + " · ELF SHA-256 " + info.librarySha256);
            logPreparation(info, log);
            return new Driver(info);
        } catch (IOException error) {
            log.write("Driver", "Importação recusada: " + error.getMessage()); throw error;
        }
    }
    private static void logPreparation(DriverPackage.Info info, PortLog log) {
        for (Map.Entry<String, String> original : info.originalLibraries.entrySet()) {
            log.write("Driver", "RPATH/RUNPATH preparado para busca no diretório privado: " + original.getKey()
                    + " · ELF original SHA-256 " + original.getValue()
                    + " · ELF instalado SHA-256 " + info.files.get(original.getKey())
                    + "; código e dependências preservados; ZIP original não alterado");
        }
    }
    static void remove(Context context, String choice, PortLog log) throws IOException {
        String name = label(context, choice);
        storage(context, false).remove(choice);
        log.write("Driver", "Removido da lista: " + name + " · id=" + choice
                + "; arquivos de loaders em uso serão liberados após encerrar seus processos");
    }
    static void select(Context context, String choice) throws IOException {
        if (!DriverStorage.choice(choice)) throw new IOException("Driver desconhecido");
        if (!SYSTEM.equals(choice) && !BuildConfig.GAME_RUNTIME) throw new IOException("Drivers personalizados requerem a versão ARM64");
        storage(context, false).select(choice);
    }
    interface SelectionOperation { void apply(String choice) throws IOException; }
    static void activateSelection(String previous, String choice, SelectionOperation configure,
                                  SelectionOperation publish) throws IOException {
        try { configure.apply(choice); publish.apply(choice); }
        catch (IOException failure) {
            if (!previous.equals(choice)) {
                try { configure.apply(previous); }
                catch (IOException restore) { failure.addSuppressed(restore); }
            }
            throw failure;
        }
    }
    static synchronized void activate(Context context, String choice, PortLog log) throws IOException {
        String previous = selected(context);
        try {
            activateSelection(previous, choice, id -> configure(context, log, id), id -> select(context, id));
            log.write("Driver", "Seleção salva após validar Vulkan: " + label(context, choice) + " · id=" + choice);
        } catch (IOException failure) {
            log.write("Driver", "Seleção anterior preservada: " + label(context, previous) + " · " + failure.getMessage());
            for (Throwable restore : failure.getSuppressed()) log.write("Driver", "Não foi possível restaurar o loader anterior: " + restore.getMessage());
            throw failure;
        }
    }
    static void configure(Context context, PortLog log) throws IOException { configure(context, log, selected(context)); }
    static synchronized void configure(Context context, PortLog log, String choice) throws IOException {
        if (!DriverStorage.choice(choice)) throw new IOException("Driver desconhecido");
        String directory = "", library = "", libraryHash = "", archiveHash = "";
        DriverPackage.Info imported = null;
        if (!SYSTEM.equals(choice)) {
            if (!BuildConfig.GAME_RUNTIME) throw new IOException("Drivers personalizados requerem a versão ARM64");
            if (TURNIP.equals(choice)) {
                directory = bundledDirectory(context, log).toString() + "/";
                library = LIBRARY; libraryHash = LIBRARY_SHA; archiveHash = ZIP_SHA;
            } else {
                DriverStorage store = storage(context, false);
                Path key = store.root.resolve(choice);
                DriverStorage.Lease lease = loadedDrivers.get(key);
                if (lease == null) {
                    lease = store.lease(choice);
                    loadedDrivers.put(key, lease);
                } else {
                    // A removed entry cannot be selected from the native handle cache.
                    DriverPackage.Info current = store.read(choice);
                    DriverPackage.verify(key, current);
                }
                imported = lease.info;
                directory = lease.directory.toString() + "/";
                library = imported.metadata.libraryName; libraryHash = imported.librarySha256;
                archiveHash = imported.archiveSha256;
            }
        }
        Path temporary = Files.createDirectories(context.getCodeCacheDir().toPath()
                .resolve("driveclub-vulkan").resolve(Integer.toString(android.os.Process.myPid())));
        log.write("Driver", "Configurando: " + label(context, choice) + " · id=" + choice
                + " · processo=" + android.os.Process.myPid() + " · API " + Build.VERSION.SDK_INT);
        if (imported != null) for (Map.Entry<String, String> file : imported.files.entrySet()) {
            if (DriverElf.libraryName(file.getKey())) log.write("Driver", "Biblioteca " + file.getKey() + " · SHA-256 " + file.getValue());
        }
        if (imported != null) logPreparation(imported, log);
        String error;
        try {
            error = configureNative(context.getApplicationInfo().nativeLibraryDir + "/", directory,
                    library, temporary.toString() + "/");
        } catch (RuntimeException | LinkageError failure) {
            throw new IOException("O carregador Vulkan não pôde configurar o driver: " + failure.getClass().getSimpleName(), failure);
        }
        if (error == null || !error.isEmpty()) {
            String message = error == null ? "Falha ao configurar o driver Vulkan" : error;
            log.write("Driver", message); throw new IOException(message);
        }
        log.write("Driver", "Carregador configurado: " + label(context, choice)
                + (SYSTEM.equals(choice) ? "" : " · ZIP SHA-256 " + archiveHash + " · ELF SHA-256 " + libraryHash));
    }

    static synchronized Path bundledDirectory(Context context, PortLog log) throws IOException {
        Path parent = Files.createDirectories(context.getNoBackupFilesDir().toPath().resolve("graphics-drivers"));
        Path target = parent.resolve("turnip-v39-" + ZIP_SHA.substring(0, 16));
        return DriverStorage.withInstallLock(parent, () -> {
            Path existing = target.resolve(LIBRARY);
            if (Files.isRegularFile(existing) && LIBRARY_SHA.equals(hash(existing))) return target;
            Path stage = Files.createTempDirectory(parent, "extract-");
            try {
                log.write("Driver", "Preparando o Turnip incluído no aplicativo");
                Path archive = stage.resolve("driver.zip");
                try (InputStream input = context.getAssets().open(ASSET); OutputStream output = Files.newOutputStream(archive)) {
                    copy(input, output);
                }
                if (!ZIP_SHA.equals(hash(archive))) throw new IOException("O pacote Turnip falhou na verificação de integridade");
                try (ZipFile zip = new ZipFile(archive.toFile())) {
                    java.util.zip.ZipEntry metadata = zip.getEntry("meta.json"), binary = zip.getEntry(LIBRARY);
                    if (metadata == null || binary == null || metadata.getSize() < 0 || metadata.getSize() > 16384)
                        throw new IOException("Pacote Turnip inválido");
                    JSONObject meta;
                    try (InputStream input = zip.getInputStream(metadata)) {
                        ByteArrayOutputStream text = new ByteArrayOutputStream();
                        copy(input, text);
                        meta = new JSONObject(new String(text.toByteArray(), java.nio.charset.StandardCharsets.UTF_8));
                    }
                    if (!TURNIP_LABEL.equals(meta.getString("name")) || !LIBRARY.equals(meta.getString("libraryName")))
                        throw new IOException("O pacote não é o Turnip Gen8 V39-patched esperado");
                    try (InputStream input = zip.getInputStream(binary); OutputStream output = Files.newOutputStream(stage.resolve(LIBRARY))) {
                        copy(input, output);
                    }
                    if (!LIBRARY_SHA.equals(hash(stage.resolve(LIBRARY)))) throw new IOException("Biblioteca Turnip inválida");
                    Files.write(stage.resolve("meta.json"), meta.toString(2).getBytes(java.nio.charset.StandardCharsets.UTF_8));
                }
                Files.delete(archive);
                if (Files.exists(target)) remove(target);
                Files.move(stage, target, StandardCopyOption.ATOMIC_MOVE);
                return target;
            } catch (JSONException e) {
                throw new IOException("Metadados inválidos no driver Turnip", e);
            } finally { if (Files.exists(stage)) remove(stage); }
        });
    }

    private static void copy(InputStream input, OutputStream output) throws IOException {
        DriverPackage.copy(input, output, DriverPackage.MAX_EXPANDED_BYTES, null);
    }
    private static String hash(Path file) throws IOException { return DriverPackage.hash(file); }
    private static void remove(Path root) throws IOException { DriverStorage.removeTree(root); }
}
