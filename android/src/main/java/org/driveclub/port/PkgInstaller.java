package org.driveclub.port;

import android.content.Context;
import android.net.Uri;
import android.os.ParcelFileDescriptor;
import android.system.ErrnoException;
import android.system.Os;
import android.system.OsConstants;
import android.system.StructStatVfs;
import android.text.format.Formatter;
import java.io.IOException;
import java.nio.file.AtomicMoveNotSupportedException;
import java.nio.file.FileVisitResult;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.SimpleFileVisitor;
import java.nio.file.StandardCopyOption;
import java.nio.file.attribute.BasicFileAttributes;
import java.util.StringJoiner;
import java.util.UUID;
import org.json.JSONArray;
import org.json.JSONException;
import org.json.JSONObject;

/** Local PS4 FPKG extraction. Publication of the returned generation belongs to GameLibrary. */
final class PkgInstaller {
    interface Progress {
        /** Called on the installation worker; return false to cancel. */
        boolean update(long done, long total, String path);
    }

    static final class Plan {
        final String titleId, title, version, contentId, fingerprint, skippedMetadata, encoded;
        final boolean isUpdate;
        final long packageBytes, extractedBytes;

        private Plan(JSONObject value, String encoded) throws JSONException {
            this.encoded = encoded;
            titleId = value.getString("titleId");
            title = value.getString("title");
            version = value.getString("version");
            contentId = value.getString("contentId");
            fingerprint = value.getString("fingerprint");
            isUpdate = value.getBoolean("isUpdate");
            packageBytes = value.getLong("packageBytes");
            extractedBytes = value.getLong("extractedBytes");
            StringJoiner omitted = new StringJoiner(", ");
            JSONArray metadata = value.optJSONArray("skippedMetadata");
            if (metadata != null) for (int i = 0; i < metadata.length(); i++) omitted.add(metadata.getString(i));
            skippedMetadata = omitted.toString();
        }
    }

    static final class Result {
        final String titleId, version;
        final boolean isUpdate;
        final Path root;
        final long extractedBytes;

        private Result(Plan plan, Path root) {
            titleId = plan.titleId;
            version = plan.version;
            isUpdate = plan.isUpdate;
            extractedBytes = plan.extractedBytes;
            this.root = root;
        }
    }

    static final class CancelledException extends IOException {
        CancelledException() { super("Instalação cancelada. A instalação anterior foi preservada."); }
    }

    private static boolean loaded;

    private static synchronized void load() throws IOException {
        if (loaded) return;
        try {
            System.loadLibrary("driveclub_pkg");
            loaded = true;
        } catch (LinkageError error) {
            throw new IOException("O extrator PKG nativo não está disponível nesta versão/arquitetura do aplicativo.", error);
        }
    }

    private static ParcelFileDescriptor open(Context context, Uri source) throws IOException {
        if (source == null) throw new IOException("Selecione um arquivo PKG.");
        ParcelFileDescriptor fd = context.getContentResolver().openFileDescriptor(source, "r");
        if (fd == null) throw new IOException("Não foi possível abrir o PKG selecionado.");
        return fd;
    }

    static Plan response(String encoded) throws IOException {
        try {
            if (encoded == null) throw new IOException("O extrator PKG não retornou um resultado.");
            JSONObject value = new JSONObject(encoded);
            if (!value.optBoolean("ok")) {
                if (value.optBoolean("cancelled")) throw new CancelledException();
                throw new IOException(value.optString("error", "Não foi possível extrair o PKG."));
            }
            return new Plan(value.getJSONObject("plan"), encoded);
        } catch (JSONException error) {
            throw new IOException("Resposta inválida do extrator PKG.", error);
        }
    }

    static Plan inspect(Context context, Uri source) throws IOException {
        load();
        try (ParcelFileDescriptor fd = open(context, source)) {
            return response(inspectNative(fd.getFd()));
        }
    }

    static Plan installInto(Context context, Uri source, Plan plan, Uri target,
                            Progress progress) throws IOException {
        load();
        return PkgMerge.withLock(context, () -> {
            cleanPreviousStaging(context);
            if (PkgMerge.recover(context) != null)
                throw new IOException("A instalação anterior ainda precisa ser ativada.");
            if (plan.isUpdate) checkBaseRegion(context, target, plan.titleId);
            try (PkgMerge.Transaction destination = new PkgMerge.Transaction(context, target, !plan.isUpdate);
                 ParcelFileDescriptor fd = open(context, source)) {
                boolean[] checkedSpace = {false};
                Plan installed = response(streamNative(fd.getFd(), plan.fingerprint, progress, (action, path) -> {
                    RuntimeFiles.checked(path);
                    switch (action) {
                        case 0: destination.mkdir(path); return 0;
                        case 1:
                            try (ParcelFileDescriptor output = destination.openFile(path)) {
                                if (!checkedSpace[0]) {
                                    checkDestination(context, output, plan.extractedBytes);
                                    checkedSpace[0] = true;
                                }
                                return output.detachFd();
                            }
                        case 2: destination.finishFile(path); return 0;
                        default: throw new IOException("Operação de gravação PKG inválida.");
                    }
                }));
                if (!plan.titleId.equals(installed.titleId) || installed.isUpdate != plan.isUpdate)
                    throw new IOException("O tipo de PKG mudou. Selecione o arquivo novamente.");
                if (!progress.update(installed.extractedBytes, installed.extractedBytes, "Validando os arquivos instalados…"))
                    throw new CancelledException();
                if (plan.isUpdate) destination.verifyUpdate(context, target);
                if (!progress.update(installed.extractedBytes, installed.extractedBytes, "Concluindo a instalação…"))
                    throw new CancelledException();
                destination.commit();
                return installed;
            }
        });
    }

    static void checkBaseRegion(Context context, Uri target, String updateTitle) throws IOException {
        try (RuntimeFiles files = new RuntimeFiles(context, target, target)) {
            if (!files.hasFile("game000.dat")) throw new IOException("A pasta ativa não contém o jogo base.");
            String baseTitle = null, chosen = null;
            StringJoiner failures = new StringJoiner("; ");
            for (String path : new String[]{"sce_sys/param.sfo", "param.sfo"}) {
                if (!files.hasFile(path)) continue;
                String detected;
                // SAF descriptors need not be regular files with a stat size, and
                // native path reopening through /proc/self/fd can fail.
                try (java.io.InputStream input = files.openInput(path)) {
                    detected = InstalledTitle.read(input);
                } catch (InstalledTitle.Conflict conflict) {
                    throw new IOException("Metadados de região conflitantes em " + path + ": " + conflict.getMessage(), conflict);
                } catch (IOException invalid) {
                    failures.add(path + ": " + invalid.getMessage());
                    continue;
                }
                if (baseTitle != null && !baseTitle.equals(detected))
                    throw new IOException("Metadados de região conflitantes: " + chosen + "=" + baseTitle
                            + ", " + path + "=" + detected + ".");
                baseTitle = detected;
                chosen = path;
            }
            if (baseTitle == null) throw new IOException("Não foi possível identificar a região do jogo base. "
                    + (failures.length() == 0 ? "param.sfo ausente." : failures.toString()));
            if (!updateTitle.equals(baseTitle))
                throw new IOException("A atualização " + updateTitle + " exige um jogo base da mesma região. Região da pasta ativa: "
                        + baseTitle + " (" + chosen + ").");
        }
    }

    static boolean supportsTitle(String titleId) {
        return "CUSA00003".equals(titleId) || "CUSA00093".equals(titleId);
    }

    private static void checkDestination(Context context, ParcelFileDescriptor output, long expectedBytes) throws IOException {
        try {
            if (!OsConstants.S_ISREG(Os.fstat(output.getFileDescriptor()).st_mode))
                throw new IOException("Escolha uma pasta em armazenamento local com acesso direto a arquivos.");
            StructStatVfs space = Os.fstatvfs(output.getFileDescriptor());
            if (space.f_frsize > 0 && space.f_bavail >= 0 && space.f_bavail < (expectedBytes + space.f_frsize - 1) / space.f_frsize)
                throw new IOException("Espaço insuficiente na pasta escolhida. A instalação precisa de "
                        + Formatter.formatFileSize(context, expectedBytes) + " e há "
                        + Formatter.formatFileSize(context, space.f_bavail * space.f_frsize) + " disponíveis.");
        } catch (ErrnoException failure) {
            throw new IOException("Não foi possível verificar o armazenamento escolhido: " + failure.getMessage(), failure);
        }
    }

    private interface Output {
        int access(int action, String path) throws IOException;
    }

    static String inspectEncoded(Context context, Uri source) throws IOException {
        return inspect(context, source).encoded;
    }

    static synchronized Result install(Context context, Uri source, Plan expected, Progress progress) throws IOException {
        if (expected == null) throw new IOException("Inspecione o PKG antes de instalar.");
        load();
        Path installed = context.getNoBackupFilesDir().toPath().resolve("driveclub/installed");
        Path staging = null;
        boolean complete = false;
        Throwable failure = null;
        try {
            Plan extracted;
            try (ParcelFileDescriptor fd = open(context, source)) {
                Plan current = response(inspectNative(fd.getFd()));
                if (!current.fingerprint.equals(expected.fingerprint))
                    throw new IOException("O PKG mudou desde a seleção. Selecione-o novamente.");
                if (progress != null && !progress.update(0, current.extractedBytes, "Verificando PKG"))
                    throw new CancelledException();
                Files.createDirectories(installed);
                cleanInterrupted(installed);
                staging = Files.createTempDirectory(installed, ".pkg-staging-");
                extracted = response(extractNative(fd.getFd(), staging.toString(), current.fingerprint, progress));
                if (!extracted.fingerprint.equals(current.fingerprint))
                    throw new IOException("Os metadados do PKG mudaram durante a instalação.");
            }
            if (extracted.isUpdate) {
                complete = true;
                return new Result(extracted, staging);
            }
            Path destination = installed.resolve("base-" + UUID.randomUUID());
            try {
                Files.move(staging, destination, StandardCopyOption.ATOMIC_MOVE);
            } catch (AtomicMoveNotSupportedException error) {
                throw new IOException("O armazenamento privado não permite concluir a instalação atomicamente.", error);
            }
            complete = true;
            return new Result(extracted, destination);
        } catch (IOException | RuntimeException | Error error) {
            failure = error;
            throw error;
        } finally {
            if (!complete && staging != null) {
                try { deleteStaging(staging); }
                catch (IOException cleanup) {
                    if (failure != null) failure.addSuppressed(cleanup);
                    else throw cleanup;
                }
            }
        }
    }

    private static void cleanPreviousStaging(Context context) throws IOException {
        Path installed = context.getNoBackupFilesDir().toPath().resolve("driveclub/installed");
        if (Files.isDirectory(installed)) cleanInterrupted(installed);
    }

    private static void cleanInterrupted(Path installed) throws IOException {
        // Installation is serialized in this process. These private temporary
        // roots can only remain after an interrupted earlier process; published
        // base-/update- roots are deliberately outside this cleanup pattern.
        try (java.nio.file.DirectoryStream<Path> children = Files.newDirectoryStream(installed, ".pkg-staging-*")) {
            for (Path child : children) deleteStaging(child);
        }
    }

    static void deleteStaging(Path staging) throws IOException {
        // This walk never follows symlinks and only visits this invocation's unique staging root.
        Files.walkFileTree(staging, new SimpleFileVisitor<Path>() {
            @Override public FileVisitResult visitFile(Path file, BasicFileAttributes attributes) throws IOException {
                Files.delete(file);
                return FileVisitResult.CONTINUE;
            }
            @Override public FileVisitResult postVisitDirectory(Path directory, IOException failure) throws IOException {
                if (failure != null) throw failure;
                Files.delete(directory);
                return FileVisitResult.CONTINUE;
            }
        });
    }

    private static native String streamNative(int fd, String fingerprint, Progress progress, Output output);
    private static native String inspectNative(int fd);
    private static native String extractNative(int fd, String staging, String fingerprint, Progress progress);
}
