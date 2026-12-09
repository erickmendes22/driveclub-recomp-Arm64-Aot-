package org.driveclub.port;

import android.content.Context;
import android.content.Intent;
import android.content.SharedPreferences;
import android.net.Uri;
import java.io.ByteArrayOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.Comparator;
import java.util.Objects;
import java.util.HashSet;
import java.util.Set;
import java.util.function.BooleanSupplier;
import java.util.stream.Stream;

/** A game folder can already include its update; a separate update is an optional overlay. */
final class GameLibrary {
    static final String BASE = "base", UPDATE = "update";
    private static final String PREVIOUS_BASE = "previous-base", PREVIOUS_UPDATE = "previous-update", CLEANUP = "pending-cleanup";
    private final Context context;
    private final SharedPreferences prefs;

    GameLibrary(Context context) {
        this.context = context.getApplicationContext();
        prefs = context.getSharedPreferences("game-library", Context.MODE_PRIVATE);
    }

    Uri folder(String key) {
        String value = prefs.getString(key, null);
        return value == null ? null : Uri.parse(value);
    }

    Uri effectiveUpdate() {
        Uri update = folder(UPDATE);
        return update == null ? folder(BASE) : update;
    }

    Uri recoverBootSource(Uri base, PortLog log) throws IOException {
        Uri update = effectiveUpdate();
        if (base.equals(update)) return base;
        try (RuntimeFiles files = new RuntimeFiles(context, update, update);
             android.os.ParcelFileDescriptor executable = files.openDescriptor("eboot.bin")) {
            return update;
        } catch (IOException | SecurityException unavailable) {
            try (RuntimeFiles files = new RuntimeFiles(context, base, base)) {
                if (!LocalGame.isVersion128(LocalGame.readInstalledEbootBuild(context, files))) return update;
            } catch (IOException | SecurityException unreadableBase) {
                unavailable.addSuppressed(unreadableBase);
                throw new IOException("Não foi possível ler eboot.bin da atualização nem da pasta do jogo.", unavailable);
            }
            clearUpdate();
            log.write("Executável", "A atualização separada ficou inacessível; usando a versão 1.28 da pasta do jogo.");
            return base;
        }
    }

    boolean matches(Uri base, Uri update) {
        return Objects.equals(base, folder(BASE)) && Objects.equals(update, effectiveUpdate());
    }

    void select(String key, Uri tree, int granted) throws IOException {
        if (!"content".equals(tree.getScheme()) || !android.provider.DocumentsContract.isTreeUri(tree))
            throw new IOException("Selecione uma pasta pelo seletor do Android");
        context.getContentResolver().takePersistableUriPermission(tree, granted &
                (Intent.FLAG_GRANT_READ_URI_PERMISSION | Intent.FLAG_GRANT_WRITE_URI_PERMISSION));
        Uri oldBase = folder(BASE), oldUpdate = folder(UPDATE);
        SharedPreferences.Editor change = prefs.edit().putString(key, tree.toString());
        rememberSelection(change, oldBase, oldUpdate);
        // A newly selected game is self-contained unless the user adds an overlay afterwards.
        if (BASE.equals(key) && !tree.equals(oldBase)) change.remove(UPDATE);
        if (!change.commit()) throw new IOException("Não foi possível salvar a pasta selecionada");
        releaseUnusedGrant(oldBase);
        releaseUnusedGrant(oldUpdate);
    }

    void clearUpdate() throws IOException {
        Uri old = folder(UPDATE);
        SharedPreferences.Editor change = prefs.edit().remove(UPDATE);
        rememberSelection(change, folder(BASE), old);
        if (!change.commit()) throw new IOException("Falha ao alterar a atualização");
        releaseUnusedGrant(old);
    }

    void releaseUnusedGrant(Uri old) {
        if (old == null || !"content".equals(old.getScheme())) return;
        Uri grant = RuntimeFiles.grantUri(old);
        for (String key : new String[]{BASE, UPDATE, PREVIOUS_BASE, PREVIOUS_UPDATE})
            if (grant.equals(RuntimeFiles.grantUri(folder(key)))) return;
        try {
            int flags = Intent.FLAG_GRANT_READ_URI_PERMISSION;
            if (hasWriteGrant(old)) flags |= Intent.FLAG_GRANT_WRITE_URI_PERMISSION;
            context.getContentResolver().releasePersistableUriPermission(grant, flags);
        } catch (SecurityException ignored) { /* The provider may already have revoked it. */ }
    }

    boolean hasWriteGrant(Uri tree) {
        if (tree == null) return false;
        if ("file".equals(tree.getScheme())) return true;
        Uri grant = RuntimeFiles.grantUri(tree);
        return context.getContentResolver().getPersistedUriPermissions().stream()
                .anyMatch(permission -> grant.equals(permission.getUri()) && permission.isWritePermission());
    }

    private void publishMergedSelection(Uri base) throws IOException {
        if (!base.equals(folder(BASE))) return;
        Set<String> cleanup = new HashSet<>(prefs.getStringSet(CLEANUP, java.util.Collections.emptySet()));
        remember(cleanup, folder(UPDATE));
        if (!prefs.edit().remove(UPDATE).putStringSet(CLEANUP, cleanup).commit())
            throw new IOException("Falha ao ativar o conteúdo aplicado na pasta do jogo");
    }

    boolean recoverMergedUpdate(PortLog log) throws IOException {
        return PkgMerge.withLock(context, () -> {
            Uri finished = PkgMerge.recover(context);
            if (finished == null) return false;
            Uri oldBase = folder(BASE), oldUpdate = folder(UPDATE);
            if (PkgMerge.committedBase(context)) {
                if (!finished.equals(oldBase)) {
                    SharedPreferences.Editor change = prefs.edit().putString(BASE, finished.toString()).remove(UPDATE);
                    rememberSelection(change, oldBase, oldUpdate);
                    if (!change.commit()) throw new IOException("Não foi possível ativar a instalação.");
                }
            } else {
                publishMergedSelection(finished);
            }
            try { PkgMerge.finish(context, finished); }
            catch (IOException | SecurityException cleanup) {
                log.write("PKG", "Instalação concluída. Limpeza temporária pendente: " + cleanup.getMessage());
            }
            releaseUnusedGrant(oldBase);
            releaseUnusedGrant(oldUpdate);
            return true;
        });
    }

    /** Publish a complete base installation or merge a complete update into the active base. */
    void publish(PkgInstaller.Result result, PortLog log, BooleanSupplier cancelled) throws IOException {
        if (!PkgInstaller.supportsTitle(result.titleId)) throw new IOException("Este PKG não pertence ao Driveclub CUSA00003 ou CUSA00093");
        Uri uri = Uri.fromFile(result.root.toFile());
        RuntimeFiles.checkedInstalledRoot(context, uri);
        Uri oldBase = folder(BASE), oldUpdate = folder(UPDATE);
        if (result.isUpdate) {
            if (oldBase == null) throw new IOException("Selecione o jogo base antes de instalar a atualização");
            if (!hasWriteGrant(oldBase)) throw new IOException("Permita gravação na pasta do jogo para aplicar a atualização");
            recoverMergedUpdate(log);
            try (RuntimeFiles base = new RuntimeFiles(context, oldBase, oldBase)) {
                if (!base.hasFile("game000.dat")) throw new IOException("A pasta selecionada não contém o jogo base");
            }
            PkgMerge.withLock(context, () -> { PkgMerge.apply(context, oldBase, result.root, cancelled); return null; });
            publishMergedSelection(oldBase);
            releaseUnusedGrant(oldUpdate);
            recoverMergedUpdate(log);
            discard(result, log);
            return;
        }
        SharedPreferences.Editor change = prefs.edit().putString(BASE, uri.toString()).remove(UPDATE);
        rememberSelection(change, oldBase, oldUpdate);
        if (!change.commit()) throw new IOException("Não foi possível ativar o PKG instalado");
        releaseUnusedGrant(oldBase);
        releaseUnusedGrant(oldUpdate);
    }

    private void rememberSelection(SharedPreferences.Editor change, Uri oldBase, Uri oldUpdate) {
        Set<String> cleanup = new HashSet<>(prefs.getStringSet(CLEANUP, java.util.Collections.emptySet()));
        remember(cleanup, oldBase);
        remember(cleanup, oldUpdate);
        change.putStringSet(CLEANUP, cleanup);
        if (folder(PREVIOUS_BASE) == null && oldBase != null) {
            change.putString(PREVIOUS_BASE, oldBase.toString());
            if (oldUpdate == null) change.remove(PREVIOUS_UPDATE);
            else change.putString(PREVIOUS_UPDATE, oldUpdate.toString());
        }
    }

    private static void remember(Set<String> cleanup, Uri uri) {
        if (uri != null && "file".equals(uri.getScheme())) cleanup.add(uri.toString());
    }

    boolean canRestorePrevious() { return folder(PREVIOUS_BASE) != null; }

    void restorePrevious() throws IOException {
        Uri base = folder(PREVIOUS_BASE), update = folder(PREVIOUS_UPDATE);
        if (base == null) throw new IOException("Não há instalação anterior para restaurar");
        Set<String> cleanup = new HashSet<>(prefs.getStringSet(CLEANUP, java.util.Collections.emptySet()));
        Uri currentBase = folder(BASE), currentUpdate = folder(UPDATE);
        remember(cleanup, currentBase);
        remember(cleanup, currentUpdate);
        SharedPreferences.Editor change = prefs.edit().putString(BASE, base.toString()).putStringSet(CLEANUP, cleanup)
                .remove(PREVIOUS_BASE).remove(PREVIOUS_UPDATE);
        if (update == null) change.remove(UPDATE); else change.putString(UPDATE, update.toString());
        if (!change.commit()) throw new IOException("Não foi possível restaurar a seleção anterior");
        releaseUnusedGrant(currentBase);
        releaseUnusedGrant(currentUpdate);
    }

    /** Old package generations are reclaimed only after the new game preparation has succeeded. */
    void finishPreparation(PortLog log) {
        Uri previousBase = folder(PREVIOUS_BASE), previousUpdate = folder(PREVIOUS_UPDATE);
        if (!prefs.edit().remove(PREVIOUS_BASE).remove(PREVIOUS_UPDATE).commit()) {
            log.write("PKG", "Preparação concluída; a limpeza da instalação anterior ficará para depois");
            return;
        }
        Set<String> failed = new HashSet<>();
        for (String uri : new HashSet<>(prefs.getStringSet(CLEANUP, java.util.Collections.emptySet())))
            if (!removeUnusedInstallation(Uri.parse(uri), log)) failed.add(uri);
        prefs.edit().putStringSet(CLEANUP, failed).apply();
        releaseUnusedGrant(previousBase);
        releaseUnusedGrant(previousUpdate);
    }

    private boolean removeUnusedInstallation(Uri previous, PortLog log) {
        if (previous == null || !"file".equals(previous.getScheme())
                || previous.equals(folder(BASE)) || previous.equals(folder(UPDATE))) return true;
        try {
            if (previous.getPath() != null && !Files.exists(new java.io.File(previous.getPath()).toPath())) return true;
            Path root = RuntimeFiles.checkedInstalledRoot(context, previous);
            try (Stream<Path> files = Files.walk(root)) {
                for (Path path : (Iterable<Path>) files.sorted(Comparator.reverseOrder())::iterator) Files.delete(path);
            }
            return true;
        } catch (IOException | java.io.UncheckedIOException | SecurityException e) {
            log.write("PKG", "Instalação ativada; não foi possível limpar a anterior: " + e.getMessage());
            return false;
        }
    }

    void discard(PkgInstaller.Result result, PortLog log) {
        if (result != null) removeUnusedInstallation(Uri.fromFile(result.root.toFile()), log);
    }

    String inspectFile(Uri uri) throws IOException {
        try (InputStream input = context.getContentResolver().openInputStream(uri)) {
            if (input == null) throw new IOException("Arquivo inacessível");
            return inspectStream(input);
        }
    }

    private String inspectStream(InputStream input) throws IOException {
        if (!PortActivity.nativeAvailable()) return "Biblioteca nativa indisponível. Consulte os logs.";
        ByteArrayOutputStream bytes = new ByteArrayOutputStream();
        byte[] block = new byte[4096];
        int count;
        while ((count = input.read(block)) != -1) {
            if (bytes.size() + count > 65536) throw new IOException("param.sfo excede o limite de 64 KiB");
            bytes.write(block, 0, count);
        }
        return PortActivity.inspect(bytes.toByteArray());
    }
}
