package org.driveclub.port;

import java.io.Closeable;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.nio.ByteBuffer;
import java.nio.channels.FileChannel;
import java.nio.channels.FileLock;
import java.nio.channels.OverlappingFileLockException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.LinkOption;
import java.nio.file.Path;
import java.nio.file.StandardCopyOption;
import java.nio.file.StandardOpenOption;
import java.util.ArrayList;
import java.util.Comparator;
import java.util.List;
import java.util.HashSet;
import java.util.Set;
import java.util.stream.Stream;

/** Immutable installations and atomic selection shared by the garage and :runtime process. */
final class DriverStorage {
    static final String BUNDLED = "turnip-27-r3", SYSTEM = "system";
    private static final Object PROCESS_LOCK = new Object();
    // POSIX locks belong to the process: closing ANY descriptor of this inode
    // releases its locks. Never open a second lease-file channel for a held path.
    private static final Set<Path> PROCESS_LEASES = new HashSet<>();
    final Path root;
    final int currentApi;
    private final String fallback, legacy;
    private final Set<String> externalLibraries;

    static final class Installed {
        final String id; final Path directory; final DriverPackage.Info info; final String error;
        Installed(Path directory, DriverPackage.Info info, String error) {
            this.directory = directory; this.id = directory.getFileName().toString(); this.info = info; this.error = error;
        }
    }
    static final class Lease implements Closeable {
        final Path directory; final DriverPackage.Info info;
        private final FileChannel channel; private final FileLock lock;
        private boolean closed;
        Lease(Path directory, DriverPackage.Info info, FileChannel channel, FileLock lock) {
            this.directory = directory; this.info = info; this.channel = channel; this.lock = lock;
        }
        @Override public void close() throws IOException {
            synchronized (PROCESS_LOCK) {
                if (closed) return;
                closed = true;
                try { lock.release(); }
                finally { try { channel.close(); } finally { PROCESS_LEASES.remove(directory); } }
            }
        }
    }
    DriverStorage(Path root, int currentApi, String fallback, String legacy, Set<String> externalLibraries) {
        this.root = root.toAbsolutePath().normalize(); this.currentApi = currentApi;
        this.fallback = fallback; this.legacy = legacy; this.externalLibraries = externalLibraries;
    }
    static boolean imported(String id) { return id != null && id.matches("import-[a-f0-9]{64}"); }
    static boolean choice(String id) { return BUNDLED.equals(id) || SYSTEM.equals(id) || imported(id); }
    interface Work<T> { T run() throws IOException; }
    static <T> T withInstallLock(Path root, Work<T> work) throws IOException {
        synchronized (PROCESS_LOCK) {
            Files.createDirectories(root);
            try (FileChannel channel = FileChannel.open(root.resolve("install.lock"), StandardOpenOption.CREATE, StandardOpenOption.WRITE);
                 FileLock ignored = channel.lock()) { return work.run(); }
        }
    }
    private <T> T locked(Work<T> work) throws IOException { return withInstallLock(root, work); }
    String selected() throws IOException {
        Path path = root.resolve("selection");
        if (!Files.exists(path, LinkOption.NOFOLLOW_LINKS)) return choice(legacy) ? legacy : fallback;
        if (!Files.isRegularFile(path, LinkOption.NOFOLLOW_LINKS) || Files.size(path) > 100)
            throw new IOException("Seleção de driver inválida");
        String value = new String(Files.readAllBytes(path), StandardCharsets.UTF_8).trim();
        if ("turnip-v39-patched".equals(value)) return BUNDLED;
        if (!choice(value)) throw new IOException("Seleção de driver desconhecida");
        return value;
    }
    private void saveSelection(String id) throws IOException {
        Path stage = Files.createTempFile(root, ".selection-", ".tmp");
        try {
            try (FileChannel channel = FileChannel.open(stage, StandardOpenOption.WRITE)) {
                ByteBuffer bytes = StandardCharsets.UTF_8.encode(id + "\n");
                while (bytes.hasRemaining()) channel.write(bytes);
                channel.force(true);
            }
            Files.move(stage, root.resolve("selection"), StandardCopyOption.ATOMIC_MOVE, StandardCopyOption.REPLACE_EXISTING);
        } finally { Files.deleteIfExists(stage); }
    }
    void select(String id) throws IOException {
        locked(() -> {
            if (!choice(id)) throw new IOException("Driver desconhecido");
            if (imported(id)) {
                DriverPackage.Info info = read(id);
                if (info.metadata.minApi > currentApi) throw new IOException("Este driver requer Android API " + info.metadata.minApi);
            }
            saveSelection(id); return null;
        });
    }
    private Path directory(String id) throws IOException {
        if (!imported(id)) throw new IOException("Somente drivers importados possuem uma instalação removível");
        Path path = root.resolve(id);
        if (!Files.isDirectory(path, LinkOption.NOFOLLOW_LINKS)) throw new IOException("Driver importado não encontrado");
        return path;
    }
    DriverPackage.Info read(String id) throws IOException {
        Path path = directory(id);
        if (Files.exists(path.resolve(DriverPackage.REMOVED), LinkOption.NOFOLLOW_LINKS)) throw new IOException("Driver removido da biblioteca");
        return DriverPackage.read(path);
    }
    List<Installed> list() throws IOException {
        return locked(() -> {
            cleanup();
            List<Installed> result = new ArrayList<>();
            try (Stream<Path> paths = Files.list(root)) {
                for (Path path : (Iterable<Path>) paths.sorted()::iterator) {
                    if (!imported(path.getFileName().toString()) || !Files.isDirectory(path, LinkOption.NOFOLLOW_LINKS)
                            || Files.exists(path.resolve(DriverPackage.REMOVED), LinkOption.NOFOLLOW_LINKS)) continue;
                    try { result.add(new Installed(path, DriverPackage.read(path), "")); }
                    catch (IOException error) { result.add(new Installed(path, null, error.getMessage())); }
                }
            }
            return result;
        });
    }
    DriverPackage.Info install(InputStream input) throws IOException {
        return locked(() -> {
            cleanup();
            Path stage = Files.createTempDirectory(root, ".install-");
            try {
                Path archive = stage.resolve("package.zip");
                try (OutputStream output = Files.newOutputStream(archive, StandardOpenOption.CREATE_NEW)) {
                    DriverPackage.copy(input, output, DriverPackage.MAX_ARCHIVE_BYTES, null);
                }
                Path payload = Files.createDirectory(stage.resolve("payload"));
                DriverPackage.Info info = DriverPackage.extract(archive, payload, currentApi, externalLibraries);
                Path target = root.resolve(info.id);
                if (Files.exists(target, LinkOption.NOFOLLOW_LINKS)) {
                    if (!Files.isDirectory(target, LinkOption.NOFOLLOW_LINKS)) throw new IOException("Instalação de driver inválida");
                    try {
                        DriverPackage.verify(target, info);
                        DriverPackage.Info prior = DriverPackage.read(target);
                        if (!prior.archiveSha256.equals(info.archiveSha256)) throw new IOException("Registro incompatível");
                        Files.deleteIfExists(target.resolve(DriverPackage.REMOVED));
                        return info; // identical package: preserve files used by a retained native loader
                    } catch (IOException corrupt) {
                        if (PROCESS_LEASES.contains(target.toRealPath()))
                            throw new IOException("A instalação está danificada e em uso. Feche o jogo e reabra o aplicativo para reinstalar.", corrupt);
                        try (FileChannel channel = useChannel(target)) {
                            FileLock exclusive = tryExclusive(channel);
                            if (exclusive == null) throw new IOException("A instalação está danificada e em uso. Feche o jogo e reabra o aplicativo para reinstalar.", corrupt);
                            try {
                                Path old = stage.resolve("previous");
                                Files.move(target, old, StandardCopyOption.ATOMIC_MOVE);
                                try { Files.move(payload, target, StandardCopyOption.ATOMIC_MOVE); }
                                catch (IOException failed) { Files.move(old, target, StandardCopyOption.ATOMIC_MOVE); throw failed; }
                            } finally { exclusive.release(); }
                        }
                        return info;
                    }
                }
                Files.move(payload, target, StandardCopyOption.ATOMIC_MOVE);
                return info;
            } finally { removeTree(stage); }
        });
    }
    Lease lease(String id) throws IOException {
        return locked(() -> {
            DriverPackage.Info info = read(id);
            if (info.metadata.minApi > currentApi) throw new IOException("Este driver requer Android API " + info.metadata.minApi);
            Path path = directory(id).toRealPath();
            DriverPackage.verify(path, info);
            if (PROCESS_LEASES.contains(path)) throw new IOException("O driver já possui um lease neste processo");
            FileChannel channel = useChannel(path);
            try {
                Lease lease = new Lease(path, info, channel, channel.lock(0, Long.MAX_VALUE, true));
                PROCESS_LEASES.add(path);
                return lease;
            } catch (IOException | RuntimeException error) { channel.close(); throw error; }
        });
    }
    void remove(String id) throws IOException {
        locked(() -> {
            Path path = directory(id); // rejects the bundled and system choices before touching anything
            Path removed = path.resolve(DriverPackage.REMOVED);
            boolean wasRemoved = Files.exists(removed, LinkOption.NOFOLLOW_LINKS);
            if (!wasRemoved) Files.createFile(removed);
            try { if (id.equals(selected())) saveSelection(fallback); }
            catch (IOException error) { if (!wasRemoved) Files.deleteIfExists(removed); throw error; }
            cleanRemoved(path);
            return null;
        });
    }
    private static FileChannel useChannel(Path directory) throws IOException {
        Path path = directory.resolve(DriverPackage.LEASE);
        if (!Files.isRegularFile(path, LinkOption.NOFOLLOW_LINKS)) throw new IOException("Registro de uso do driver ausente");
        return FileChannel.open(path, StandardOpenOption.READ, StandardOpenOption.WRITE);
    }
    private static FileLock tryExclusive(FileChannel channel) throws IOException {
        try { return channel.tryLock(); }
        catch (OverlappingFileLockException inThisProcess) { return null; }
    }
    private void cleanRemoved(Path path) throws IOException {
        // Loaded libraries may still open packaged dependencies. A tombstone hides
        // the driver immediately, while this cross-process lock preserves its files.
        if (PROCESS_LEASES.contains(path.toRealPath())) return;
        try (FileChannel channel = useChannel(path)) {
            FileLock exclusive = tryExclusive(channel);
            if (exclusive == null) return;
            try { removeTree(path); } finally { exclusive.release(); }
        }
    }
    private void cleanup() throws IOException {
        try (Stream<Path> paths = Files.list(root)) {
            for (Path path : (Iterable<Path>) paths::iterator) {
                String name = path.getFileName().toString();
                if (name.startsWith(".install-") || name.startsWith(".selection-")) removeTree(path);
                else if (imported(name) && Files.isDirectory(path, LinkOption.NOFOLLOW_LINKS)
                        && Files.exists(path.resolve(DriverPackage.REMOVED), LinkOption.NOFOLLOW_LINKS)) cleanRemoved(path);
            }
        }
    }
    static void removeTree(Path root) throws IOException {
        if (!Files.exists(root, LinkOption.NOFOLLOW_LINKS)) return;
        try (Stream<Path> paths = Files.walk(root)) {
            for (Path path : (Iterable<Path>) paths.sorted(Comparator.reverseOrder())::iterator) Files.delete(path);
        }
    }
}
