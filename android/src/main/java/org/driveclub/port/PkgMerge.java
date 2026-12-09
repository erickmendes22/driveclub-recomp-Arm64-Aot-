package org.driveclub.port;

import android.content.ContentResolver;
import android.content.Context;
import android.database.Cursor;
import android.net.Uri;
import android.os.ParcelFileDescriptor;
import android.provider.DocumentsContract;
import android.provider.DocumentsContract.Document;
import java.io.DataInputStream;
import java.io.DataOutputStream;
import java.io.EOFException;
import java.io.FileOutputStream;
import java.nio.channels.FileChannel;
import java.nio.channels.FileLock;
import java.nio.channels.OverlappingFileLockException;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.LinkOption;
import java.nio.file.Path;
import java.nio.file.StandardCopyOption;
import java.nio.file.StandardOpenOption;
import java.util.ArrayList;
import java.util.Collections;
import java.util.List;
import java.util.UUID;
import java.util.function.BooleanSupplier;
import java.util.stream.Stream;

/** Journal writes to the selected game folder, with restart recovery. */
final class PkgMerge {
    private static final int DIRECTORY = 1, NEW_FILE = 2, EXISTING_FILE = 3;

    private interface Tree {
        int kind(String path) throws IOException; // 0 absent, 1 directory, 2 file
        void mkdir(String path) throws IOException;
        ParcelFileDescriptor createFile(String path) throws IOException;
        boolean empty() throws IOException;
        void move(String from, String to) throws IOException;
        void delete(String path, boolean directory) throws IOException;
    }

    private static final class Record {
        final int kind;
        final String path, temporary, backup;

        Record(int kind, String path, String id, int index, boolean legacy) {
            this.kind = kind;
            this.path = path;
            String parent = path.substring(0, path.lastIndexOf('/') + 1);
            String prefix = parent + (legacy ? ".driveclub-" : "driveclub-pkg-") + id + "-" + index;
            temporary = prefix + (legacy ? "-new" : "-new.bin");
            backup = prefix + (legacy ? "-old" : "-old.bin");
        }
    }

    private static Path journal(Context context) {
        return context.getNoBackupFilesDir().toPath().resolve("driveclub/pkg-merge");
    }

    private static void syncWrite(Path path, byte[] bytes) throws IOException {
        try (FileOutputStream out = new FileOutputStream(path.toFile())) {
            out.write(bytes);
            out.getFD().sync();
        }
    }

    private static void removeJournal(Path journal) throws IOException {
        Path retired = journal.resolveSibling(".pkg-cleanup-" + UUID.randomUUID());
        Files.move(journal, retired, StandardCopyOption.ATOMIC_MOVE);
        PkgInstaller.deleteStaging(retired);
    }

    interface Locked<T> {
        T run() throws IOException;
    }

    static <T> T withLock(Context context, Locked<T> work) throws IOException {
        Path parent = journal(context).getParent();
        Files.createDirectories(parent);
        try (FileChannel channel = FileChannel.open(parent.resolve("pkg.lock"),
                StandardOpenOption.CREATE, StandardOpenOption.WRITE)) {
            FileLock lock;
            try { lock = channel.tryLock(); }
            catch (OverlappingFileLockException otherWorker) { lock = null; }
            if (lock == null) throw new IOException("Há uma instalação em andamento. Aguarde a conclusão.");
            try (FileLock held = lock) { return work.run(); }
        }
    }

    static final class Transaction implements AutoCloseable {
        private final Context context;
        private final Path journal;
        private final Tree tree;
        private final String id = UUID.randomUUID().toString();
        private final FileOutputStream file;
        private final DataOutputStream records;
        private int index;
        private Record pending;
        private boolean committed, ebootWritten;

        Transaction(Context context, Uri target, boolean base) throws IOException {
            this.context = context;
            tree = open(context, target);
            if (base && !tree.empty())
                throw new IOException("Escolha uma pasta vazia para instalar o jogo base.");
            journal = journal(context);
            Files.createDirectory(journal);
            try {
                syncWrite(journal.resolve("target"), (target + "\n" + id + (base ? "\nbase" : "\nupdate"))
                        .getBytes(StandardCharsets.UTF_8));
                file = new FileOutputStream(journal.resolve("entries").toFile());
                records = new DataOutputStream(file);
            } catch (IOException | RuntimeException failure) {
                try { removeJournal(journal); }
                catch (IOException cleanup) { failure.addSuppressed(cleanup); }
                throw failure;
            }
        }

        private Record record(int kind, String path) throws IOException {
            Record record = new Record(kind, path, id, index++, false);
            if (kind != DIRECTORY && (tree.kind(record.temporary) != 0 || tree.kind(record.backup) != 0))
                throw new IOException("Conflito de arquivo temporário na pasta do jogo");
            records.writeByte(kind);
            records.writeUTF(path);
            records.flush();
            file.getFD().sync();
            return record;
        }

        void mkdir(String path) throws IOException {
            if (path.isEmpty()) return;
            int kind = tree.kind(path);
            if (kind == DIRECTORY) return;
            if (kind != 0) throw new IOException("Conflito de pasta no PKG: " + path);
            mkdir(parent(path));
            record(DIRECTORY, path);
            tree.mkdir(path);
        }

        private static String parent(String path) {
            int slash = path.lastIndexOf('/');
            return slash < 0 ? "" : path.substring(0, slash);
        }

        ParcelFileDescriptor openFile(String path) throws IOException {
            if (pending != null) throw new IOException("O arquivo anterior do PKG continua aberto");
            mkdir(parent(path));
            int old = tree.kind(path);
            if (old == DIRECTORY) throw new IOException("Conflito de arquivo no PKG: " + path);
            pending = record(old == 0 ? NEW_FILE : EXISTING_FILE, path);
            return tree.createFile(pending.temporary);
        }

        void finishFile(String path) throws IOException {
            if (pending == null || !path.equals(pending.path)) throw new IOException("Arquivo do PKG fora de ordem");
            if (pending.kind == EXISTING_FILE) tree.move(path, pending.backup);
            tree.move(pending.temporary, path);
            pending = null;
            if ("eboot.bin".equals(path)) ebootWritten = true;
        }

        void verifyUpdate(Context context, Uri target) throws IOException {
            if (!ebootWritten) throw new IOException("O PKG de atualização não contém eboot.bin.");
            System.loadLibrary("driveclub_android");
            try (RuntimeFiles files = new RuntimeFiles(context, target, target)) {
                String build = LocalGame.readInstalledEbootBuild(context, files);
                if (!LocalGame.isVersion128(build))
                    throw new IOException("O eboot.bin do PKG não é da atualização 1.28" +
                            (build == null || build.isEmpty() ? "." : " (" + build + ")."));
            }
        }

        void commit() throws IOException {
            if (pending != null) throw new IOException("O PKG terminou com um arquivo incompleto");
            Path marker = journal.resolve("commit-pending");
            syncWrite(marker, new byte[]{1});
            Files.move(marker, journal.resolve("committed"), StandardCopyOption.ATOMIC_MOVE);
            committed = true;
        }

        @Override public void close() throws IOException {
            try { records.close(); }
            finally { if (!committed) recover(context); }
        }
    }

    static void apply(Context context, Uri base, Path staging, BooleanSupplier cancelled) throws IOException {
        try (Transaction transaction = new Transaction(context, base, false);
             Stream<Path> paths = Files.walk(staging)) {
            for (Path source : (Iterable<Path>) paths::iterator) {
                if (cancelled.getAsBoolean()) throw new PkgInstaller.CancelledException();
                if (source.equals(staging)) continue;
                String relative = staging.relativize(source).toString();
                if (Files.isDirectory(source, LinkOption.NOFOLLOW_LINKS)) {
                    transaction.mkdir(relative);
                } else {
                    try (ParcelFileDescriptor.AutoCloseOutputStream out =
                                 new ParcelFileDescriptor.AutoCloseOutputStream(transaction.openFile(relative))) {
                        Files.copy(source, out);
                        out.getFD().sync();
                    }
                    transaction.finishFile(relative);
                }
            }
            if (cancelled.getAsBoolean()) throw new PkgInstaller.CancelledException();
            transaction.commit();
        }
    }

    /** Roll back an interrupted update, or return the completed target for selection publication. */
    static Uri recover(Context context) throws IOException {
        Path journal = journal(context);
        if (Files.isDirectory(journal.getParent())) {
            try (java.nio.file.DirectoryStream<Path> retired = Files.newDirectoryStream(journal.getParent(), ".pkg-cleanup-*")) {
                for (Path path : retired) PkgInstaller.deleteStaging(path);
            }
        }
        if (!Files.isDirectory(journal)) return null;
        Path entries = journal.resolve("entries");
        if (!Files.exists(entries) || Files.size(entries) == 0) {
            removeJournal(journal);
            return null;
        }
        List<String> target = Files.readAllLines(journal.resolve("target"), StandardCharsets.UTF_8);
        if (target.size() != 2 && (target.size() != 3 ||
                (!"base".equals(target.get(2)) && !"update".equals(target.get(2))))) throw new IOException("Registro de atualização inválido");
        Uri base = Uri.parse(target.get(0));
        if (Files.exists(journal.resolve("committed"))) return base;
        restore(open(context, base), read(entries, target.get(1), target.size() == 2), false);
        removeJournal(journal);
        return null;
    }

    static boolean committedBase(Context context) throws IOException {
        List<String> target = Files.readAllLines(journal(context).resolve("target"), StandardCharsets.UTF_8);
        return target.size() == 3 && "base".equals(target.get(2));
    }

    static void finish(Context context, Uri base) throws IOException {
        Path journal = journal(context);
        List<String> target = Files.readAllLines(journal.resolve("target"), StandardCharsets.UTF_8);
        restore(open(context, base), read(journal.resolve("entries"), target.get(1), target.size() == 2), true);
        removeJournal(journal);
    }

    private static List<Record> read(Path entries, String id, boolean legacy) throws IOException {
        if (!id.matches("[0-9a-f-]{36}")) throw new IOException("Identificador de atualização inválido");
        List<Record> records = new ArrayList<>();
        try (DataInputStream in = new DataInputStream(Files.newInputStream(entries))) {
            for (;;) {
                try {
                    int kind = in.readUnsignedByte();
                    String relative = in.readUTF();
                    if (kind < DIRECTORY || kind > EXISTING_FILE) throw new IOException("Entrada inválida no registro do PKG");
                    RuntimeFiles.checked(relative);
                    records.add(new Record(kind, relative, id, records.size(), legacy));
                } catch (EOFException complete) { break; } // A partial last record precedes any change to that path.
            }
        }
        Collections.reverse(records);
        return records;
    }

    private static void restore(Tree tree, List<Record> records, boolean committed) throws IOException {
        for (Record record : records) {
            if (record.kind == DIRECTORY) {
                if (!committed) tree.delete(record.path, true);
                continue;
            }
            if (!committed && tree.kind(record.backup) != 0) {
                tree.delete(record.path, false);
                tree.move(record.backup, record.path);
            } else if (!committed && record.kind == NEW_FILE && tree.kind(record.temporary) == 0) {
                tree.delete(record.path, false);
            }
            if (committed) tree.delete(record.backup, false);
            tree.delete(record.temporary, false);
        }
    }

    private static Tree open(Context context, Uri target) throws IOException {
        if ("file".equals(target.getScheme())) return new LocalTree(RuntimeFiles.checkedInstalledRoot(context, target));
        if (!"content".equals(target.getScheme()) || !DocumentsContract.isTreeUri(target))
            throw new IOException("Pasta do jogo inválida para atualização");
        return new DocumentTree(context.getContentResolver(), target);
    }

    private static final class LocalTree implements Tree {
        private final Path root;
        LocalTree(Path root) { this.root = root; }
        private Path path(String relative) throws IOException {
            RuntimeFiles.checked(relative);
            Path result = root;
            for (Path part : root.getFileSystem().getPath(relative)) {
                result = result.resolve(part);
                if (Files.isSymbolicLink(result)) throw new IOException("Link encontrado na pasta do jogo: " + relative);
            }
            return result;
        }
        public int kind(String name) throws IOException {
            Path file = path(name);
            if (Files.isDirectory(file)) return DIRECTORY;
            if (Files.isRegularFile(file)) return NEW_FILE;
            if (Files.exists(file)) throw new IOException("Tipo de arquivo inválido: " + name);
            return 0;
        }
        public void mkdir(String name) throws IOException { Files.createDirectory(path(name)); }
        public ParcelFileDescriptor createFile(String name) throws IOException {
            Path destination = path(name);
            Files.createFile(destination);
            return ParcelFileDescriptor.open(destination.toFile(), ParcelFileDescriptor.MODE_WRITE_ONLY);
        }
        public boolean empty() throws IOException {
            try (Stream<Path> children = Files.list(root)) { return !children.findAny().isPresent(); }
        }
        public void move(String from, String to) throws IOException {
            if (kind(to) != 0) throw new IOException("O destino surgiu durante a atualização: " + to);
            Files.move(path(from), path(to), StandardCopyOption.ATOMIC_MOVE);
        }
        public void delete(String name, boolean directory) throws IOException {
            if (kind(name) == (directory ? DIRECTORY : NEW_FILE)) Files.delete(path(name));
        }
    }

    static final String INSTALL_DIRECTORY = "Drive Club";

    static Uri baseInstallDirectory(Context context, Uri parent) throws IOException {
        DocumentTree tree = new DocumentTree(context.getContentResolver(), parent);
        DocumentTree.Node directory = tree.find(INSTALL_DIRECTORY);
        if (directory == null) return tree.create(INSTALL_DIRECTORY, Document.MIME_TYPE_DIR);
        if (directory.kind != DIRECTORY || tree.child(directory.uri, null) != null)
            throw new IOException("Já existe conteúdo em " + INSTALL_DIRECTORY + ". Use a instalação existente ou escolha outro destino.");
        return directory.uri;
    }

    private static final class DocumentTree implements Tree {
        private final ContentResolver resolver;
        private final Uri grant, root;
        private static final class Node {
            final Uri uri;
            final int kind;
            Node(Uri uri, int kind) { this.uri = uri; this.kind = kind; }
        }

        DocumentTree(ContentResolver resolver, Uri tree) {
            this.resolver = resolver;
            grant = tree;
            root = DocumentsContract.buildDocumentUriUsingTree(tree, RuntimeFiles.rootDocumentId(tree));
        }

        private Node find(String name) throws IOException {
            RuntimeFiles.checked(name);
            Node current = new Node(root, DIRECTORY);
            if (name.isEmpty()) return current;
            for (String child : name.split("/")) {
                if (current == null || current.kind != DIRECTORY) return null;
                current = child(current.uri, child);
            }
            return current;
        }

        private Node child(Uri parent, String name) throws IOException {
            Uri children = DocumentsContract.buildChildDocumentsUriUsingTree(grant, DocumentsContract.getDocumentId(parent));
            String[] columns = {Document.COLUMN_DOCUMENT_ID, Document.COLUMN_DISPLAY_NAME, Document.COLUMN_MIME_TYPE};
            try (Cursor rows = resolver.query(children, columns, null, null, null)) {
                if (rows == null) throw new IOException("Não foi possível listar a pasta do jogo");
                while (rows.moveToNext()) {
                    String label = rows.getString(1);
                    if (label == null || rows.isNull(0)) continue;
                    if (name != null && !name.equals(label)) continue;
                    Uri uri = DocumentsContract.buildDocumentUriUsingTree(grant, rows.getString(0));
                    return new Node(uri, Document.MIME_TYPE_DIR.equals(rows.getString(2)) ? DIRECTORY : NEW_FILE);
                }
            }
            return null;
        }

        private String leaf(String path) { return path.substring(path.lastIndexOf('/') + 1); }

        private Uri create(String name, String mime) throws IOException {
            int slash = name.lastIndexOf('/');
            Node parent = find(slash < 0 ? "" : name.substring(0, slash));
            if (parent == null || parent.kind != DIRECTORY) throw new IOException("Pasta de destino ausente: " + name);
            Uri uri = DocumentsContract.createDocument(resolver, parent.uri, mime, leaf(name));
            Node node = child(parent.uri, leaf(name));
            if (uri == null || node == null || !DocumentsContract.getDocumentId(uri).equals(DocumentsContract.getDocumentId(node.uri))) {
                if (uri != null) DocumentsContract.deleteDocument(resolver, uri);
                throw new IOException("O provedor não criou o destino exato: " + name);
            }
            return uri;
        }

        public int kind(String name) throws IOException { Node node = find(name); return node == null ? 0 : node.kind; }
        public void mkdir(String name) throws IOException { create(name, Document.MIME_TYPE_DIR); }
        public ParcelFileDescriptor createFile(String name) throws IOException {
            Uri uri = create(name, "application/octet-stream");
            ParcelFileDescriptor descriptor = resolver.openFileDescriptor(uri, "rw");
            if (descriptor == null) throw new IOException("Falha ao abrir destino: " + name);
            return descriptor;
        }
        public boolean empty() throws IOException { return child(root, null) == null; }
        public void move(String from, String to) throws IOException {
            Node node = find(from);
            if (node == null || find(to) != null) throw new IOException("Conflito ao aplicar o PKG em: " + to);
            Uri renamed = DocumentsContract.renameDocument(resolver, node.uri, leaf(to));
            if (renamed == null) throw new IOException("O provedor não conseguiu renomear " + from + " para " + to);
            if (find(to) == null) {
                DocumentsContract.renameDocument(resolver, renamed, leaf(from));
                throw new IOException("O provedor não conseguiu renomear " + from + " para " + to);
            }
        }
        public void delete(String name, boolean directory) throws IOException {
            Node node = find(name);
            if (node == null || node.kind != (directory ? DIRECTORY : NEW_FILE)) return;
            if (directory && child(node.uri, null) != null) return;
            if (!DocumentsContract.deleteDocument(resolver, node.uri)) throw new IOException("Falha ao limpar arquivo temporário: " + name);
        }
    }
}
