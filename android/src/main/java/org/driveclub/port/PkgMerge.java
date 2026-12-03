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
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.LinkOption;
import java.nio.file.Path;
import java.nio.file.StandardCopyOption;
import java.util.ArrayList;
import java.util.Collections;
import java.util.List;
import java.util.UUID;
import java.util.function.BooleanSupplier;
import java.util.stream.Stream;

/** Merge a fully extracted update into the selected base, with restart recovery. */
final class PkgMerge {
    private static final int DIRECTORY = 1, NEW_FILE = 2, EXISTING_FILE = 3;

    private interface Tree {
        int kind(String path) throws IOException; // 0 absent, 1 directory, 2 file
        void mkdir(String path) throws IOException;
        void write(Path source, String path) throws IOException;
        void move(String from, String to) throws IOException;
        void delete(String path, boolean directory) throws IOException;
    }

    private static final class Record {
        final int kind;
        final String path, temporary, backup;

        Record(int kind, String path, String id, int index) {
            this.kind = kind;
            this.path = path;
            String parent = path.substring(0, path.lastIndexOf('/') + 1);
            temporary = parent + ".driveclub-" + id + "-" + index + "-new";
            backup = parent + ".driveclub-" + id + "-" + index + "-old";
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

    static void apply(Context context, Uri base, Path staging, BooleanSupplier cancelled) throws IOException {
        Tree tree = open(context, base);
        Path journal = journal(context);
        Files.createDirectory(journal);
        String id = UUID.randomUUID().toString();
        try {
            syncWrite(journal.resolve("target"), (base.toString() + "\n" + id).getBytes(StandardCharsets.UTF_8));
            try (FileOutputStream file = new FileOutputStream(journal.resolve("entries").toFile());
                 DataOutputStream records = new DataOutputStream(file);
                 Stream<Path> paths = Files.walk(staging)) {
                int index = 0;
                for (Path source : (Iterable<Path>) paths::iterator) {
                    if (cancelled.getAsBoolean()) throw new PkgInstaller.CancelledException();
                    if (source.equals(staging)) continue;
                    String relative = staging.relativize(source).toString();
                    int old = tree.kind(relative);
                    boolean directory = Files.isDirectory(source, LinkOption.NOFOLLOW_LINKS);
                    if (directory && old == DIRECTORY) continue;
                    if (directory ? old != 0 : old == DIRECTORY) throw new IOException("Conflito de pasta no PKG: " + relative);
                    Record record = new Record(directory ? DIRECTORY : old == 0 ? NEW_FILE : EXISTING_FILE,
                            relative, id, index++);
                    if (tree.kind(record.temporary) != 0 || tree.kind(record.backup) != 0)
                        throw new IOException("Conflito de arquivo temporário na pasta do jogo");
                    records.writeByte(record.kind);
                    records.writeUTF(record.path);
                    records.flush();
                    file.getFD().sync();
                    if (directory) {
                        tree.mkdir(relative);
                    } else {
                        tree.write(source, record.temporary);
                        if (old != 0) tree.move(relative, record.backup);
                        tree.move(record.temporary, relative);
                    }
                }
            }
            if (cancelled.getAsBoolean()) throw new PkgInstaller.CancelledException();
            syncWrite(journal.resolve("committed"), new byte[]{1});
        } catch (IOException | RuntimeException failure) {
            try { recover(context); }
            catch (IOException | RuntimeException recovery) { failure.addSuppressed(recovery); }
            throw failure;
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
        if (target.size() != 2) throw new IOException("Registro de atualização inválido");
        Uri base = Uri.parse(target.get(0));
        if (Files.exists(journal.resolve("committed"))) return base;
        restore(open(context, base), read(entries, target.get(1)), false);
        removeJournal(journal);
        return null;
    }

    static void finish(Context context, Uri base) throws IOException {
        Path journal = journal(context);
        List<String> target = Files.readAllLines(journal.resolve("target"), StandardCharsets.UTF_8);
        restore(open(context, base), read(journal.resolve("entries"), target.get(1)), true);
        removeJournal(journal);
    }

    private static List<Record> read(Path entries, String id) throws IOException {
        if (!id.matches("[0-9a-f-]{36}")) throw new IOException("Identificador de atualização inválido");
        List<Record> records = new ArrayList<>();
        try (DataInputStream in = new DataInputStream(Files.newInputStream(entries))) {
            for (;;) {
                try {
                    int kind = in.readUnsignedByte();
                    String relative = in.readUTF();
                    if (kind < DIRECTORY || kind > EXISTING_FILE) throw new IOException("Entrada inválida no registro do PKG");
                    RuntimeFiles.checked(relative);
                    records.add(new Record(kind, relative, id, records.size()));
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
        public void write(Path source, String name) throws IOException { Files.move(source, path(name), StandardCopyOption.ATOMIC_MOVE); }
        public void move(String from, String to) throws IOException {
            if (kind(to) != 0) throw new IOException("O destino surgiu durante a atualização: " + to);
            Files.move(path(from), path(to), StandardCopyOption.ATOMIC_MOVE);
        }
        public void delete(String name, boolean directory) throws IOException {
            if (kind(name) == (directory ? DIRECTORY : NEW_FILE)) Files.delete(path(name));
        }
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
            root = DocumentsContract.buildDocumentUriUsingTree(tree, DocumentsContract.getTreeDocumentId(tree));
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
            if (uri == null || node == null) {
                if (uri != null) DocumentsContract.deleteDocument(resolver, uri);
                throw new IOException("O provedor não criou o destino exato: " + name);
            }
            return uri;
        }

        public int kind(String name) throws IOException { Node node = find(name); return node == null ? 0 : node.kind; }
        public void mkdir(String name) throws IOException { create(name, Document.MIME_TYPE_DIR); }
        public void write(Path source, String name) throws IOException {
            Uri uri = create(name, "application/octet-stream");
            ParcelFileDescriptor descriptor = resolver.openFileDescriptor(uri, "w");
            if (descriptor == null) throw new IOException("Falha ao abrir destino: " + name);
            try (ParcelFileDescriptor.AutoCloseOutputStream out = new ParcelFileDescriptor.AutoCloseOutputStream(descriptor)) {
                Files.copy(source, out);
                out.getFD().sync();
            }
        }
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
