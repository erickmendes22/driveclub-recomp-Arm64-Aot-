package org.driveclub.port;

import android.content.Context;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.nio.channels.FileChannel;
import java.nio.channels.FileLock;
import java.nio.channels.OverlappingFileLockException;
import java.nio.file.Files;
import java.nio.file.LinkOption;
import java.nio.file.Path;
import java.nio.file.StandardCopyOption;
import java.nio.file.StandardOpenOption;
import java.util.Comparator;
import java.util.HashSet;
import java.util.Set;
import java.util.stream.Stream;
import java.util.zip.ZipEntry;
import java.util.zip.ZipInputStream;
import java.util.zip.ZipOutputStream;

final class SaveBackup {
    private static final String ROOT = "savedata/";
    private static final int MAX_ENTRIES = 8192;
    private static final long MAX_BYTES = 512L * 1024 * 1024;

    static Path userDirectory(Context context) {
        return context.getNoBackupFilesDir().toPath().resolve("driveclub/user");
    }

    static FileChannel lock(Path user) throws IOException {
        Files.createDirectories(user);
        FileChannel channel = FileChannel.open(user.resolve(".savedata.lock"),
                StandardOpenOption.CREATE, StandardOpenOption.WRITE);
        try {
            FileLock lock = channel.tryLock();
            if (lock == null) throw new IOException("O jogo ou outro processo está usando os saves.");
            recover(user);
            return channel;
        } catch (OverlappingFileLockException busy) {
            channel.close();
            throw new IOException("Os saves estão em uso.", busy);
        } catch (IOException failure) {
            channel.close();
            throw failure;
        }
    }

    private static void recover(Path user) throws IOException {
        Path saves = user.resolve("savedata"), previous = user.resolve(".savedata.previous");
        if (!Files.exists(saves) && Files.isDirectory(previous))
            Files.move(previous, saves, StandardCopyOption.ATOMIC_MOVE);
    }

    static void exportTo(Path user, OutputStream destination) throws IOException {
        try (FileChannel ignored = lock(user); ZipOutputStream zip = new ZipOutputStream(destination)) {
            Path saves = user.resolve("savedata");
            if (!Files.isDirectory(saves, LinkOption.NOFOLLOW_LINKS))
                throw new IOException("Nenhum save encontrado.");
            int count = 0;
            long total = 0;
            try (Stream<Path> files = Files.walk(saves)) {
                for (Path file : (Iterable<Path>) files::iterator) {
                    if (!Files.isRegularFile(file, LinkOption.NOFOLLOW_LINKS)) continue;
                    total += Files.size(file);
                    if (++count > MAX_ENTRIES || total > MAX_BYTES)
                        throw new IOException("O backup excede o tamanho permitido.");
                    String relative = saves.relativize(file).toString();
                    RuntimeFiles.checked(relative);
                    zip.putNextEntry(new ZipEntry(ROOT + relative));
                    Files.copy(file, zip);
                    zip.closeEntry();
                }
            }
            if (count == 0) throw new IOException("Nenhum save encontrado.");
        }
    }

    static void importFrom(Path user, InputStream source) throws IOException {
        try (FileChannel ignored = lock(user)) {
            Path stage = Files.createTempDirectory(user, ".savedata-import-");
            try {
                extract(source, stage);
                Path saves = user.resolve("savedata"), previous = user.resolve(".savedata.previous");
                if (Files.exists(saves)) {
                    remove(previous);
                    Files.move(saves, previous, StandardCopyOption.ATOMIC_MOVE);
                }
                try { Files.move(stage, saves, StandardCopyOption.ATOMIC_MOVE); }
                catch (IOException failure) {
                    try { recover(user); }
                    catch (IOException recovery) { failure.addSuppressed(recovery); }
                    throw failure;
                }
            } finally {
                remove(stage);
            }
        }
    }

    private static void extract(InputStream source, Path stage) throws IOException {
        byte[] block = new byte[65536];
        long bytes = 0;
        int entries = 0, files = 0;
        Set<String> names = new HashSet<>();
        try (ZipInputStream zip = new ZipInputStream(source)) {
            for (ZipEntry entry; (entry = zip.getNextEntry()) != null; zip.closeEntry()) {
                String name = entry.getName();
                if (++entries > MAX_ENTRIES || !name.startsWith(ROOT))
                    throw new IOException("ZIP de saves inválido.");
                String relative = name.substring(ROOT.length());
                if (entry.isDirectory() && relative.endsWith("/"))
                    relative = relative.substring(0, relative.length() - 1);
                RuntimeFiles.checked(relative);
                if (!names.add(relative) || (relative.isEmpty() && !entry.isDirectory()))
                    throw new IOException("Entrada de save duplicada ou inválida.");
                Path target = stage.resolve(relative);
                if (entry.isDirectory()) {
                    if (zip.read() != -1) throw new IOException("Pasta inválida no ZIP de saves.");
                    Files.createDirectories(target);
                    continue;
                }
                files++;
                Files.createDirectories(target.getParent());
                try (OutputStream out = Files.newOutputStream(target, StandardOpenOption.CREATE_NEW)) {
                    for (int size; (size = zip.read(block)) != -1; ) {
                        bytes += size;
                        if (bytes > MAX_BYTES) throw new IOException("O backup excede o tamanho permitido.");
                        out.write(block, 0, size);
                    }
                }
            }
        }
        if (files == 0) throw new IOException("O ZIP não contém saves.");
    }

    private static void remove(Path path) throws IOException {
        if (!Files.exists(path, LinkOption.NOFOLLOW_LINKS)) return;
        try (Stream<Path> files = Files.walk(path)) {
            for (Path file : (Iterable<Path>) files.sorted(Comparator.reverseOrder())::iterator)
                Files.delete(file);
        }
    }
}
