package org.driveclub.port;

import android.content.Context;
import android.content.SharedPreferences;
import android.net.Uri;
import android.os.ParcelFileDescriptor;
import android.util.AtomicFile;
import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.Comparator;
import java.util.StringJoiner;
import java.util.stream.Stream;

/** Prepare selected folders or installed packages entirely on this device. */
final class LocalGame {
    static final int EXECUTABLE_BUILD = 8;
    static final String SUPPORTED_VERSION = "1.28";
    interface Progress { void update(int stage, String message); }
    private static native String prepareNative(String root, int frameMode, int internalHeight,
                                                int outputHeight, boolean disableMotionBlur, int variableFpsLimit,
                                                boolean disablePhotomodeProcessing, boolean freePhotomodeCamera,
                                                int graphicsPatches, Progress progress);
    static native String sfoTitleNative(String path);
    private static native String ebootBuildNative(String path) throws IOException;

    static String readInstalledEbootBuild(Context context, RuntimeFiles files) throws IOException {
        Path temp = Files.createTempFile(context.getCacheDir().toPath(), "installed-eboot-", ".bin");
        try {
            try (InputStream input = files.openInput("eboot.bin")) {
                Files.copy(input, temp, java.nio.file.StandardCopyOption.REPLACE_EXISTING);
            }
            return ebootBuildNative(temp.toString());
        } finally {
            Files.deleteIfExists(temp);
        }
    }

    static boolean isVersion128(String build) {
        return build != null && build.startsWith("PM.01.28.");
    }

    static String versionLabel(String build) {
        if (build == null || build.isEmpty()) return "";
        return Integer.parseInt(build.substring(3, 5)) + "." + build.substring(6, 8);
    }
    private static final String[] MODULES = {"sce_module/libc.prx", "sce_module/libSceFios2.prx", "libtbb.prx",
            "libfmod.prx", "libfmodstudio.prx", "iksemelGNMm.prx", "logiWheel.prx", "oskGNMm.prx"};

    private static void copy(RuntimeFiles files, String relative, Path dest) throws IOException {
        Files.createDirectories(dest.getParent());
        try (InputStream in = files.openInput(relative)) {
            Files.copy(in, dest);
        }
    }

    private static void remove(Path path) throws IOException {
        if (!Files.exists(path)) return;
        try (Stream<Path> entries = Files.walk(path)) {
            for (Path item : (Iterable<Path>) entries.sorted(Comparator.reverseOrder())::iterator)
                Files.delete(item);
        }
    }

    private static String sourceStamp(Context context, Uri base, Uri update, PerformanceSettings settings) throws IOException {
        StringBuilder stamp = new StringBuilder().append(BuildConfig.CPU_AOT ? LocalAot.preparationFingerprint(context) : BuildConfig.VERSION_NAME).append('\n')
                .append(base).append('\n').append(update).append('\n').append(settings.compilerKey());
        try (RuntimeFiles baseFiles = new RuntimeFiles(context, base, base);
             RuntimeFiles updateFiles = new RuntimeFiles(context, update, update)) {
            String[] inputs = {"game000.dat", "eboot.bin", "sce_sys/param.sfo", "param.sfo"};
            for (String name : inputs) {
                stamp.append('\n').append(name).append(':').append(java.util.Arrays.toString(baseFiles.statFile(name)))
                        .append(':').append(java.util.Arrays.toString(updateFiles.statFile(name)));
            }
            for (String name : MODULES) {
                stamp.append('\n').append(name).append(':').append(java.util.Arrays.toString(baseFiles.statFile(name)))
                        .append(':').append(java.util.Arrays.toString(updateFiles.statFile(name)));
            }
        }
        return stamp.toString();
    }

    private static boolean hasArtifacts(Path generation) {
        for (String name : new String[]{"boot-linked.bin", "content.bin", "patches.bin"})
            if (!Files.isRegularFile(generation.resolve("work/prep").resolve(name))) return false;
        return Files.isRegularFile(generation.resolve("update/sce_sys/param.sfo")) && LocalAot.available(generation);
    }

    static boolean complete(Path generation, PerformanceSettings settings) {
        try { return hasArtifacts(generation) && settings.samePatches(PerformanceSettings.readPrepared(generation)); }
        catch (IOException invalid) { return false; }
    }

    private static boolean refreshRuntimeProfile(Path generation, PerformanceSettings settings, PortLog log) throws IOException {
        if (!hasArtifacts(generation)) return false;
        PerformanceSettings prepared;
        try { prepared = PerformanceSettings.readPrepared(generation); }
        catch (IOException invalid) { return false; }
        if (!prepared.compilerKey().equals(settings.compilerKey())) return false;
        if (!prepared.samePatches(settings)) {
            AtomicFile file = new AtomicFile(generation.resolve("work/prep/android-options.txt").toFile());
            FileOutputStream output = file.startWrite();
            try {
                output.write(settings.preparationKey().getBytes(StandardCharsets.US_ASCII));
                file.finishWrite(output);
            } catch (IOException failure) {
                file.failWrite(output);
                throw failure;
            }
            log.write("Desempenho", "Perfil atualizado na preparação existente, sem compilação ARM64. " + settings.summary());
        }
        return true;
    }

    static synchronized Path prepare(Context context, GameLibrary library, Uri base, Uri update,
                                     boolean refresh, PerformanceSettings settings, PortLog log, Progress progress) throws IOException {
        Path root = context.getNoBackupFilesDir().toPath().resolve("driveclub");
        Files.createDirectories(root);
        SharedPreferences state = context.getSharedPreferences("native-runtime", Context.MODE_PRIVATE);
        String active = state.getString("active", "");
        String stamp = sourceStamp(context, base, update, settings);
        if (!refresh && !active.isEmpty() && base.toString().equals(state.getString("base", ""))
                && update.toString().equals(state.getString("update", ""))
                && stamp.equals(state.getString("sourceStamp", ""))) {
            if (!library.matches(base, update) || !settings.samePatches(PerformanceSettings.read(context))) return null;
            if (refreshRuntimeProfile(root.resolve(active), settings, log)) {
                log.write("Preparação local", "Reutilizando arquivos preparados neste aparelho");
                library.finishPreparation(log);
                return root.resolve(active);
            }
        }
        // Remove interrupted staging directories; preserve the last complete generation on failure.
        try (Stream<Path> children = Files.list(root)) {
            for (Path path : (Iterable<Path>) children::iterator)
                if (path.getFileName().toString().startsWith("local-")
                        && !path.getFileName().toString().equals(active)) remove(path);
        }
        Path next = Files.createTempDirectory(root, "local-");
        boolean published = false;
        try (RuntimeFiles baseFiles = new RuntimeFiles(context, base, base);
             RuntimeFiles updateFiles = new RuntimeFiles(context, update, update);
             ParcelFileDescriptor fd = baseFiles.openDescriptor("game000.dat")) {
            log.write("Preparação local", "Lendo executável e módulos no aparelho");
            log.write("Executável", update.equals(base) ? "eboot.bin da pasta do jogo"
                    : "file".equals(update.getScheme()) ? "eboot.bin da atualização instalada por PKG"
                    : "eboot.bin da pasta de atualização selecionada");
            Path updateDir = next.resolve("update");
            Path baseDir = Files.createDirectories(next.resolve("base"));
            // PrepareGame checks the base archive exists. Keep its real descriptor alive
            // through the call so that even very large archives stay in the selected tree.
            Files.createSymbolicLink(baseDir.resolve("game000.dat"), new File("/proc/self/fd/" + fd.getFd()).toPath());
            copy(updateFiles, "eboot.bin", updateDir.resolve("eboot.bin"));
            RuntimeFiles metadata = updateFiles.hasFile("sce_sys/param.sfo") || updateFiles.hasFile("param.sfo")
                    ? updateFiles : baseFiles;
            copy(metadata, metadata.hasFile("sce_sys/param.sfo") ? "sce_sys/param.sfo" : "param.sfo",
                    updateDir.resolve("sce_sys/param.sfo"));
            StringJoiner stagedModules = new StringJoiner(", ");
            for (String name : MODULES) {
                boolean baseFirst = name.startsWith("libfmod");
                RuntimeFiles first = baseFirst ? baseFiles : updateFiles;
                RuntimeFiles second = baseFirst ? updateFiles : baseFiles;
                RuntimeFiles source = first.hasFile(name) ? first : second.hasFile(name) ? second : null;
                // Stage what is available. The Driveclub loader checks which modules are required.
                if (source == null) continue;
                copy(source, name, updateDir.resolve(name));
                stagedModules.add(name);
            }
            log.write("Módulos", stagedModules.setEmptyValue("Nenhum módulo encontrado nas pastas selecionadas").toString());
            try (InputStream xml = context.getAssets().open("DriveClub.xml")) {
                Files.copy(xml, next.resolve("patches.xml"));
            }
            log.write("Desempenho", settings.summary() + "\n" + settings.effectsSummary());
            String error = prepareNative(next.toString(), settings.frameMode, settings.internalHeight,
                    settings.outputHeight, settings.disableMotionBlur, settings.variableFpsLimit,
                    settings.disablePhotomodeProcessing, settings.freePhotomodeCamera, settings.graphicsPatches, progress);
            if (!error.isEmpty()) throw new IOException(error);
            if (BuildConfig.CPU_AOT) LocalAot.prepare(context, next, log, progress);
            remove(baseDir);
            // The loader reads this small metadata file directly at startup. Game
            // content remains in the selected document trees for the runtime bridge.
            try (Stream<Path> inputs = Files.list(updateDir)) {
                for (Path item : (Iterable<Path>) inputs::iterator)
                    if (!item.getFileName().toString().equals("sce_sys")) remove(item);
            }
            Files.delete(next.resolve("patches.xml"));
            if (!complete(next, settings)) throw new IOException("A preparação local não gerou todos os arquivos e opções necessários");
            if (!library.matches(base, update) || !settings.samePatches(PerformanceSettings.read(context))) return null;
            published = state.edit().putString("active", next.getFileName().toString())
                    .putString("base", base.toString()).putString("update", update.toString())
                    .putString("sourceStamp", stamp).commit();
            if (!published) throw new IOException("Falha ao salvar estado local");
            log.write("Preparação local", "Módulos vinculados e patches compilados no aparelho");
            library.finishPreparation(log);
            if (!active.isEmpty()) {
                try { remove(root.resolve(active)); }
                catch (IOException | java.io.UncheckedIOException e) {
                    log.write("Preparação local", "Nova preparação ativa; limpeza da anterior pendente: " + e.getMessage());
                }
            }
            return next;
        } finally {
            if (!published) remove(next);
        }
    }
}
