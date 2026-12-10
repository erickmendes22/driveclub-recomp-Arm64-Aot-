// SPDX-License-Identifier: GPL-2.0-or-later
package org.driveclub.port;

import android.content.Context;
import java.io.BufferedReader;
import java.io.DataInputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.InputStreamReader;
import java.nio.charset.StandardCharsets;
import java.nio.file.DirectoryStream;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.Paths;
import java.nio.file.StandardCopyOption;
import java.security.MessageDigest;
import java.security.NoSuchAlgorithmException;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;
import java.util.Locale;
import java.util.regex.Matcher;
import java.util.regex.Pattern;
import org.json.JSONException;
import org.json.JSONObject;

/** Local, no-TSO ARM64 preparation. Compiled units and working shards remain app-private. */
final class LocalAot {
    private static final String DIGEST = "[a-f0-9]{64}";
    private static final String READY = "aot-ready-v46";
    private static final String LIBRARY = "libdriveclubaot.so";
    private static final String COMPILER_VERSION = "3-tlou-string";
    // The ARM64 optimization level is part of the prepared library's identity.
    private static final int AOT_CACHE_REVISION = 46;
    private static final String[] BUNDLE = {
        "helpers-aarch64.o", "libbbcpu-stub.so", "libm.so", "libclang_rt.builtins-aarch64-android.a"
    };
    // The GoW III local profile uses two workers to bound RAM and resumes finished shards.
    private static final List<String> FLAGS = Arrays.asList(
            "--target", "aarch64", "--host", "armv8.2", "--resume-entries",
            "--no-callee-saved", "-O2", "--no-nice", "--progress", "--resume",
            "--jobs", "2", "--shards", "64");
    private static final Pattern TRAPS = Pattern.compile("units with bbr_trap \\(unsupported ops\\):\\s*(\\d+)");

    private static String readText(Path path) throws IOException {
        return new String(Files.readAllBytes(path), StandardCharsets.UTF_8);
    }

    static boolean available(Path generation) {
        if (!BuildConfig.CPU_AOT) return true;
        try {
            return Files.isRegularFile(cachePath(generation).resolve(LIBRARY));
        } catch (IOException invalid) {
            return false;
        }
    }

    static String preparationFingerprint(Context context) throws IOException {
        String compiler = hash(Paths.get(context.getApplicationInfo().nativeLibraryDir, "libbbrecomp.so"));
        try (InputStream hooks = context.getAssets().open("aot/hooks-driveclub.txt");
             InputStream patches = context.getAssets().open("DriveClub.xml")) {
            return "linked-android-aot-v" + AOT_CACHE_REVISION + ":" + compiler + ":" + hash(hooks) + ":" + hash(patches);
        }
    }

    static Path forLaunch(Path generation) throws IOException {
        Path work = cachePath(generation);
        Path prep = generation.resolve("work/prep");
        String compilerHash = readText(work.resolve("compiler.sha256")).trim();
        String hooksHash = hash(work.resolve("variants/hooks-driveclub.txt"));
        if (!cacheKey(prep, compilerHash, hooksHash).equals(work.getFileName().toString())) {
            throw new IOException("A preparação AOT mudou. Compile o ARM64 novamente.");
        }
        verifiedUnits(work);
        return work.resolve(LIBRARY);
    }

    private static Path cachePath(Path generation) throws IOException {
        String key = readText(generation.resolve(READY)).trim();
        if (!key.matches(DIGEST)) throw new IOException("Identificador do cache AOT inválido");
        return generation.getParent().resolve("aot").resolve(key);
    }

    static void prepare(Context context, Path generation, PortLog log,
                        LocalGame.Progress progress) throws IOException {
        Path compiler = Paths.get(context.getApplicationInfo().nativeLibraryDir, "libbbrecomp.so");
        if (!Files.isExecutable(compiler)) throw new IOException("Compilador ARM64 ausente no APK");
        Path prep = generation.resolve("work/prep");
        String compilerHash = hash(compiler);
        String hooksHash;
        try (InputStream hooks = context.getAssets().open("aot/hooks-driveclub.txt")) {
            hooksHash = hash(hooks);
        }
        String key = cacheKey(prep, compilerHash, hooksHash);
        Path work = Files.createDirectories(generation.getParent().resolve("aot").resolve(key));
        Path manifest = work.resolve("compiler.sha256");
        if (Files.isRegularFile(work.resolve(LIBRARY))) {
            try {
                boolean recover = Files.notExists(manifest);
                if (!recover && !readText(manifest).trim().equals(compilerHash)) {
                    throw new IOException("Identidade do compilador em cache mudou");
                }
                // Work's key already binds the compiler and all prepared input bytes.
                // The static catalog is also checked before recovering an unpublished 0.42 result.
                if (!hooksHash.equals(hash(work.resolve("variants/hooks-driveclub.txt")))) {
                    throw new IOException("Catalogo de hooks em cache mudou");
                }
                // The old validator could throw AFTER successful linking and JSON
                // publication, but BEFORE the manifest was written. Recover only
                // a complete library with matching SHA, ABI, report and unit table.
                long units = verifiedUnits(work);
                if (recover) publish(manifest, compilerHash);
                publish(generation.resolve(READY), key);
                log.write("ARM64 AOT", (recover ? "Compilacao local recuperada sem recompilar: "
                        : "Cache local validado: ") + units + " unidades, TSO desativado");
                return;
            } catch (IOException invalid) {
                log.write("ARM64 AOT", "Cache nao reutilizado: " + invalid.getMessage());
                // Keep compiler-verified shards for --resume if a rebuild is needed.
            }
        }
        Files.deleteIfExists(manifest);
        Path bundle = Files.createDirectories(work.resolve("bundle"));
        for (String name : BUNDLE) {
            try (InputStream input = context.getAssets().open("aot/bundle/" + name)) {
                Files.copy(input, bundle.resolve(name), StandardCopyOption.REPLACE_EXISTING);
            }
        }
        Path variants = Files.createDirectories(work.resolve("variants"));
        try (InputStream hooks = context.getAssets().open("aot/hooks-driveclub.txt")) {
            Files.copy(hooks, variants.resolve("hooks-driveclub.txt"), StandardCopyOption.REPLACE_EXISTING);
        }
        Files.copy(prep.resolve("hooks-masked.txt"), variants.resolve("hooks-masked.txt"), StandardCopyOption.REPLACE_EXISTING);
        Path input = work.resolve("compiler-input.bin");
        Path modules = work.resolve("link.json");
        Path game = generation.resolve("update");
        Path compileLog = work.resolve("compile.txt");
        Files.deleteIfExists(work.resolve(LIBRARY));
        Files.deleteIfExists(work.resolve("libdriveclubaot.json"));
        Files.deleteIfExists(compileLog);
        Path requiredEntries = work.resolve("required-entries.txt");
        Path unitMap = work.resolve("unit-map.txt");
        Files.deleteIfExists(requiredEntries);
        Files.deleteIfExists(unitMap);
        try {
            progress.update(76, "Preparando a imagem ARM64 local");
            List<Long> patchedEntries = AotBootImage.write(prep.resolve("boot-linked.bin"), prep.resolve("patches.bin"), input, modules);
            List<Long> hookEntries = AotEntryCoverage.readHookEntries(variants.resolve("hooks-driveclub.txt"));
            List<Long> nativeTargets = new ArrayList<>(patchedEntries);
            nativeTargets.addAll(hookEntries);
            List<String> entries = AotEntryCoverage.write(requiredEntries, nativeTargets, prep.resolve("entries-masked.txt"));
            log.write("ARM64 AOT", "Entradas obrigatorias: " + entries.size() + " (" + patchedEntries.size()
                    + " em codigo injetado; " + hookEntries.size() + " destinos de hooks)");
            List<String> command = new ArrayList<>(Arrays.asList(compiler.toString(), "--boot", input.toString(),
                    "--game-dir", game.toString(), "--prx-dir", game.toString(),
                    "--so", work.resolve(LIBRARY).toString(), "--stats", compileLog.toString(),
                    "--bundle-dir", bundle.toString(), "--variants", variants.toString()));
            command.addAll(Arrays.asList("--dump-units", unitMap.toString()));
            if (!entries.isEmpty()) command.addAll(Arrays.asList("--extra-entries", requiredEntries.toString(),
                    "--check-entries", String.join(",", entries)));
            command.addAll(FLAGS);
            log.write("ARM64 AOT", "Compilando executável, módulos e patches no aparelho. TSO desativado.");
            run(command, work, log, progress);
            logUntranslatedUnits(work, log);
            long units = verifiedUnits(work);
            publish(manifest, compilerHash);
            publish(generation.resolve(READY), key);
            progress.update(100, "ARM64 local validado");
            log.write("ARM64 AOT", "Compilação concluída: " + units + " unidades validadas");
        } finally {
            Files.deleteIfExists(input);
            Files.deleteIfExists(modules);
        }
    }

    private static void run(List<String> command, Path work, PortLog log,
                            LocalGame.Progress progress) throws IOException {
        Process process = new ProcessBuilder(command).directory(work.toFile())
                .redirectErrorStream(true).start();
        boolean complete = false;
        int lastProgress = 76;
        String error = "";
        try (BufferedReader stream = new BufferedReader(new InputStreamReader(
                process.getInputStream(), StandardCharsets.UTF_8))) {
            for (String line; (line = stream.readLine()) != null;) {
                if (line.startsWith("BBR-PROGRESS ")) {
                    String[] tokens = line.split(" ");
                    if (tokens.length == 4) {
                        int percent = progress(tokens);
                        if (percent > lastProgress) {
                            lastProgress = percent;
                            progress.update(percent, "Compilando ARM64 no aparelho (" + tokens[1] + ")");
                        }
                    }
                } else if (!line.trim().isEmpty()) {
                    complete |= line.equals("BBR-DONE 0");
                    if (line.startsWith("BBR-ERROR ")) error = line.substring(10);
                    log.write("Compilador ARM64", line);
                }
            }
            int status = process.waitFor();
            if (status != 0 || !complete) {
                throw new IOException("Compilador ARM64 encerrou com " + status
                        + (error.isEmpty() ? ". Consulte o diagnóstico." : ": " + error));
            }
        } catch (InterruptedException interrupted) {
            Thread.currentThread().interrupt();
            throw new IOException("Compilação ARM64 interrompida", interrupted);
        } finally {
            if (process.isAlive()) process.destroy();
        }
    }

    private static int progress(String[] tokens) {
        switch (tokens[1]) {
            case "compile":
                try {
                    double fraction = (double) Long.parseLong(tokens[2]) /
                            Math.max(1, Long.parseLong(tokens[3]));
                    return 78 + (int) (18 * Math.max(0, Math.min(1, fraction)));
                } catch (NumberFormatException invalid) { return 78; }
            case "discover": return 77;
            case "lift": return 78;
            case "link": return 97;
            case "json": return 99;
            default: return 76;
        }
    }

    private static long verifiedUnits(Path work) throws IOException {
        Path library = work.resolve(LIBRARY);
        byte[] elf = new byte[20];
        try (DataInputStream raw = new DataInputStream(Files.newInputStream(library))) { raw.readFully(elf); }
        if (elf[0] != 0x7f || elf[1] != 'E' || elf[2] != 'L'
                || elf[3] != 'F' || elf[4] != 2 || elf[5] != 1 || elf[16] != 3
                || elf[17] != 0 || (elf[18] & 0xff) != 183 || elf[19] != 0) {
            throw new IOException("Resultado AOT não é uma biblioteca ARM64");
        }
        try {
            JSONObject meta = new JSONObject(readText(work.resolve("libdriveclubaot.json")));
            long units = meta.optLong("unit_count");
            String stats = readText(work.resolve("compile.txt"));
            Matcher traps = TRAPS.matcher(stats);
            if (meta.optInt("abi_version") != 2 || units <= 0 || meta.optLong("so_size") != Files.size(library) ||
                    !COMPILER_VERSION.equals(meta.optString("compiler_version")) ||
                    !meta.optString("so_sha256").equals(hash(library)) || !traps.find() ||
                    stats.contains("LoadMemTSO") || stats.contains("StoreMemTSO")) {
                throw new IOException("O cache AOT falhou na validação do ABI, SHA-256 ou relatório");
            }
            if (!traps.group(1).equals("0")) {
                throw new IOException("AOT deixou " + traps.group(1) + " unidades sem tradução ARM64");
            }
            AotEntryCoverage.requireUnits(work.resolve("required-entries.txt"), work.resolve("unit-map.txt"), units);
            return units;
        } catch (JSONException invalid) {
            throw new IOException("Metadados AOT inválidos", invalid);
        }
    }

    private static void logUntranslatedUnits(Path work, PortLog log) {
        try (DirectoryStream<Path> shards = Files.newDirectoryStream(work, LIBRARY + ".*.o.stat")) {
            for (Path shard : shards) {
                try (BufferedReader lines = Files.newBufferedReader(shard, StandardCharsets.UTF_8)) {
                    for (String line; (line = lines.readLine()) != null;) {
                        if (!line.startsWith("traps ")) continue;
                        if (!line.equals("traps 0")) {
                            String[] fields = line.split(" ", 21);
                            StringBuilder offsets = new StringBuilder();
                            for (int i = 2; i < Math.min(20, fields.length); i++) {
                                if (fields[i].matches("[0-9a-f]+")) offsets.append(" +0x").append(fields[i]);
                            }
                            if (fields.length == 21) offsets.append(" …");
                            log.write("ARM64 AOT", shard.getFileName() + " · " + fields[1] + " unidades sem tradução" + offsets);
                        }
                        break;
                    }
                }
            }
        } catch (IOException invalid) {
            log.write("ARM64 AOT", "Falha ao ler o relatório de endereços: " + invalid.getMessage());
        }
    }

    private static String cacheKey(Path prep, String compilerHash, String hooksHash) throws IOException {
        if (!compilerHash.matches(DIGEST) || !hooksHash.matches(DIGEST))
            throw new IOException("Identidade do compilador ou do catálogo AOT inválida");
        return hex(digest().digest((AOT_CACHE_REVISION + "\ncoverage-v2\n" + FLAGS + "\n"
                + compilerHash + "\n" + hooksHash + "\n" + hash(prep.resolve("boot-linked.bin")) + "\n"
                + hash(prep.resolve("patches.bin")) + "\n" + hash(prep.resolve("hooks-masked.txt")) + "\n"
                + hash(prep.resolve("entries-masked.txt"))).getBytes(StandardCharsets.UTF_8)));
    }

    private static MessageDigest digest() {
        try { return MessageDigest.getInstance("SHA-256"); }
        catch (NoSuchAlgorithmException unavailable) { throw new AssertionError(unavailable); }
    }

    private static String hash(Path path) throws IOException {
        try (InputStream file = Files.newInputStream(path)) {
            return hash(file);
        }
    }

    private static String hash(InputStream file) throws IOException {
        MessageDigest digest = digest();
        byte[] buffer = new byte[256 * 1024];
        for (int n; (n = file.read(buffer)) != -1;) digest.update(buffer, 0, n);
        return hex(digest.digest());
    }

    private static String hex(byte[] raw) {
        StringBuilder value = new StringBuilder(raw.length * 2);
        for (byte b : raw) value.append(String.format(Locale.ROOT, "%02x", b & 0xff));
        return value.toString();
    }

    private static void publish(Path file, String value) throws IOException {
        Path tmp = file.resolveSibling(file.getFileName() + ".tmp");
        Files.write(tmp, (value + "\n").getBytes(StandardCharsets.UTF_8));
        Files.move(tmp, file, StandardCopyOption.ATOMIC_MOVE, StandardCopyOption.REPLACE_EXISTING);
    }
}
