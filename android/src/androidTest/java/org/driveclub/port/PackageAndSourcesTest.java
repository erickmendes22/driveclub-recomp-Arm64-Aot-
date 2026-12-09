package org.driveclub.port;

import android.content.Context;
import android.content.ContextWrapper;
import android.content.SharedPreferences;
import android.net.Uri;
import android.test.InstrumentationTestCase;
import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.IOException;
import java.io.InputStream;
import java.nio.charset.StandardCharsets;
import java.nio.file.FileVisitResult;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.SimpleFileVisitor;
import java.nio.file.attribute.BasicFileAttributes;
import java.util.Arrays;
import java.util.HashMap;
import java.util.HashSet;
import java.util.Map;
import java.util.Set;
import java.util.TreeSet;
import java.util.UUID;
import java.util.concurrent.atomic.AtomicLong;
import java.util.stream.Stream;

/** Real JNI extraction and source publication, restricted to this test's private namespace. */
public final class PackageAndSourcesTest extends InstrumentationTestCase {
    private static final String BASE_EXECUTABLE = "BASE-EXECUTABLE-FIXTURE\n";
    private static final String BASE_ARCHIVE = "BASE-ARCHIVE-FIXTURE\n";
    private static final String UPDATE_EXECUTABLE = "UPDATE-EXECUTABLE-FIXTURE\n";
    private static final String UPDATE_PAYLOAD = "UPDATE-PAYLOAD\n";
    private static final String SAVE = "progress that must survive installations\n";
    private Path sandbox, installed, save;
    private IsolatedContext context;
    private GameLibrary library;
    private PortLog log;

    @Override protected void setUp() throws Exception {
        super.setUp();
        Context target = getInstrumentation().getTargetContext();
        sandbox = Files.createTempDirectory(target.getCacheDir().toPath(), "driveclub-package-test-");
        context = new IsolatedContext(target, sandbox);
        installed = context.getNoBackupFilesDir().toPath().resolve("driveclub/installed");
        save = context.getNoBackupFilesDir().toPath().resolve("driveclub/user/savedata/CUSA00093/progress.dat");
        Files.createDirectories(save.getParent());
        Files.write(save, SAVE.getBytes(StandardCharsets.UTF_8));
        library = new GameLibrary(context);
        log = new PortLog(context);
    }

    @Override protected void tearDown() throws Exception {
        try {
            if (context != null) context.removeTestPreferences();
            if (sandbox != null) deleteTree(sandbox);
        } finally { super.tearDown(); }
    }

    public void testNativeBaseAndUpdatePublicationPreservesArchiveAndSaves() throws Exception {
        PkgInstaller.Result base = installFixture("driveclub-base-test.pkg", false, "01.00");
        assertNull("Extraction must not publish a partially selected game", library.folder(GameLibrary.BASE));
        assertEquals(BASE_EXECUTABLE, read(base.root.resolve("eboot.bin")));
        assertEquals(BASE_ARCHIVE, read(base.root.resolve("game000.dat")));
        library.publish(base, log, () -> false);
        Uri baseUri = Uri.fromFile(base.root.toFile());
        assertEquals(baseUri, library.folder(GameLibrary.BASE));
        assertNull(library.folder(GameLibrary.UPDATE));
        assertEquals(baseUri, library.effectiveUpdate());
        assertEquals(SAVE, read(save));

        PkgInstaller.Result update = installFixture("driveclub-update-test.pkg", true, "01.28");
        assertNull("The old selection must remain active until publication", library.folder(GameLibrary.UPDATE));
        assertFalse("The update fixture contains no base archive", Files.exists(update.root.resolve("game000.dat")));
        library.publish(update, log, () -> false);
        assertEquals(baseUri, library.folder(GameLibrary.BASE));
        assertNull(library.folder(GameLibrary.UPDATE));
        assertEquals(baseUri, library.effectiveUpdate());
        assertTrue(library.matches(baseUri, baseUri));
        assertEquals(UPDATE_EXECUTABLE, read(base.root.resolve("eboot.bin")));
        assertEquals(BASE_ARCHIVE, read(base.root.resolve("game000.dat")));
        assertMerged();
        assertEquals(SAVE, read(save));
        noStaging();

        // The updated base remains available until real local preparation of its replacement succeeds.
        PkgInstaller.Result replacement = installFixture("driveclub-base-test.pkg", false, "01.00");
        library.publish(replacement, log, () -> false);
        assertTrue("Keep the previous base until preparation succeeds", Files.exists(base.root));
        assertFalse("Discard the update staging directory after the merge", Files.exists(update.root));
        assertEquals(Uri.fromFile(replacement.root.toFile()), library.folder(GameLibrary.BASE));
        assertNull(library.folder(GameLibrary.UPDATE));
        assertEquals(SAVE, read(save));
        try (RuntimeFiles files = new RuntimeFiles(context, library.folder(GameLibrary.BASE), library.effectiveUpdate())) {
            assertEquals(BASE_EXECUTABLE, read(files, "eboot.bin"));
            assertEquals(BASE_ARCHIVE, read(files, "game000.dat"));
        }
        noStaging();
    }

    public void testCancelledAndCorruptExtractionKeepPublishedGameAndRemoveStaging() throws Exception {
        PkgInstaller.Result base = installFixture("driveclub-base-test.pkg", false, "01.00");
        library.publish(base, log, () -> false);
        PkgInstaller.Result update = installFixture("driveclub-update-test.pkg", true, "01.28");
        library.publish(update, log, () -> false);
        Map<String, ?> preferences = new HashMap<>(context.getSharedPreferences("game-library", Context.MODE_PRIVATE).getAll());
        Set<String> existing = installedPaths();

        Path interrupted = Files.createDirectories(installed.resolve(".pkg-staging-interrupted"));
        Files.write(interrupted.resolve("partial.bin"), new byte[]{1,2,3});
        Uri updateSource = fixture("driveclub-update-test.pkg");
        PkgInstaller.Plan updatePlan = PkgInstaller.inspect(context, updateSource);
        AtomicLong cancelledAfterBytes = new AtomicLong();
        try {
            PkgInstaller.install(context, updateSource, updatePlan, (done, total, path) -> {
                cancelledAfterBytes.set(Math.max(cancelledAfterBytes.get(), done));
                return done == 0;
            });
            fail("Cancellation after a native write must stop installation");
        } catch (PkgInstaller.CancelledException expected) {
            assertTrue("Cancellation must reach native extraction, after metadata was written", cancelledAfterBytes.get() > 0);
        }
        assertFalse("An interrupted process must not leave orphan staging on the next installation", Files.exists(interrupted));
        assertPublishedUnchanged(preferences, existing, base);

        Uri corruptSource = fixture("driveclub-corrupt-test.pkg");
        PkgInstaller.Plan corruptPlan = PkgInstaller.inspect(context, corruptSource);
        assertEquals("The corrupt fixture retains valid PKG metadata", "CUSA00093", corruptPlan.titleId);
        AtomicLong corruptProgress = new AtomicLong();
        try {
            PkgInstaller.install(context, corruptSource, corruptPlan, (done, total, path) -> {
                corruptProgress.set(Math.max(corruptProgress.get(), done));
                return true;
            });
            fail("Corrupt compressed file data must fail extraction");
        } catch (IOException expected) {
            assertFalse("Corruption is an extraction failure, not user cancellation", expected instanceof PkgInstaller.CancelledException);
            assertTrue("Corrupt data must be detected during extraction after staging writes", corruptProgress.get() > 0);
        }
        assertPublishedUnchanged(preferences, existing, base);
    }

    public void testCancelledMergeRestoresFilesInTheActiveFolder() throws Exception {
        PkgInstaller.Result base = installFixture("driveclub-base-test.pkg", false, "01.00");
        library.publish(base, log, () -> false);
        PkgInstaller.Result update = installFixture("driveclub-update-test.pkg", true, "01.28");
        AtomicLong calls = new AtomicLong();
        try {
            library.publish(update, log, () -> calls.incrementAndGet() >= 4);
            fail("The merge must roll back on cancellation");
        } catch (PkgInstaller.CancelledException expected) {
            assertEquals(BASE_EXECUTABLE, read(base.root.resolve("eboot.bin")));
            assertEquals(BASE_ARCHIVE, read(base.root.resolve("game000.dat")));
            assertFalse(Files.exists(base.root.resolve("update-only.bin")));
            assertNull(library.folder(GameLibrary.UPDATE));
        } finally { library.discard(update, log); }
        assertFalse(Files.exists(installed.getParent().resolve("pkg-merge")));
        assertEquals(SAVE, read(save));
    }

    public void testDirectInstallActivatesOnlyAfterExtraction() throws Exception {
        Path folder = Files.createDirectories(installed.resolve("chosen-folder"));
        Uri target = Uri.fromFile(folder.toFile());
        Uri source = fixture("driveclub-eu-base-test.pkg");
        PkgInstaller.Plan plan = PkgInstaller.inspect(context, source);
        assertEquals("CUSA00003", plan.titleId);
        PkgInstaller.installInto(context, source, plan, target,
                (done, total, name) -> true);
        assertNull(library.folder(GameLibrary.BASE));
        assertTrue(library.recoverMergedUpdate(log));
        assertEquals(target, library.folder(GameLibrary.BASE));
        assertEquals(BASE_ARCHIVE, read(folder.resolve("game000.dat")));
        assertEquals(BASE_EXECUTABLE, read(folder.resolve("eboot.bin")));
        assertEquals("The chosen directory is the only installed generation", 1L,
                installedPaths().stream().filter(path -> !path.contains("/")).count());
        assertEquals(SAVE, read(save));
        Uri update = fixture("driveclub-update-test.pkg");
        try {
            PkgInstaller.installInto(context, update, PkgInstaller.inspect(context, update), target,
                    (done, total, name) -> true);
            fail("A US update must not modify a European base");
        } catch (IOException expected) {
            assertTrue(expected.toString(), expected.getMessage().contains("mesma região"));
        }
        assertEquals(BASE_EXECUTABLE, read(folder.resolve("eboot.bin")));
        assertFalse(Files.exists(folder.resolve("update-only.bin")));
        noStaging();
    }

    private static byte[] regionSfo(String title, String content) {
        java.util.LinkedHashMap<String, String> fields = new java.util.LinkedHashMap<>();
        if (title != null) fields.put("TITLE_ID", title);
        if (content != null) fields.put("CONTENT_ID", content);
        java.nio.ByteBuffer b = java.nio.ByteBuffer.allocate(1024).order(java.nio.ByteOrder.LITTLE_ENDIAN);
        int keys = 20 + 16*fields.size(), values = keys;
        for (String key : fields.keySet()) values += key.length()+1;
        b.putInt(0x46535000).putInt(0x101).putInt(keys).putInt(values).putInt(fields.size());
        int keyOffset = 0, valueOffset = 0, record = 20;
        for (java.util.Map.Entry<String, String> entry : fields.entrySet()) {
            byte[] key = (entry.getKey()+"\0").getBytes(StandardCharsets.US_ASCII);
            byte[] value = (entry.getValue()+"\0").getBytes(StandardCharsets.US_ASCII);
            b.position(record);
            b.putShort((short)keyOffset).putShort((short)0x0204).putInt(value.length).putInt(value.length).putInt(valueOffset);
            b.position(keys+keyOffset); b.put(key);
            b.position(values+valueOffset); b.put(value);
            keyOffset += key.length; valueOffset += value.length; record += 16;
        }
        return java.util.Arrays.copyOf(b.array(), values+valueOffset);
    }

    public void testEuropeanRegionUsesStructuredContentIdAndRejectsConflicts() throws Exception {
        String eu = "EP9000-CUSA00003_00-XXXXXXXXXXXXXXXX";
        String us = "UP9000-CUSA00093_00-XXXXXXXXXXXXXXXX";
        assertEquals("CUSA00003", InstalledTitle.parse(regionSfo("CUSA00003", eu)));
        assertEquals("CUSA00003", InstalledTitle.parse(regionSfo(null, eu)));
        assertEquals("CUSA00003", InstalledTitle.parse(regionSfo("", eu)));
        assertEquals("CUSA00093", InstalledTitle.parse(regionSfo("CUSA00093", null)));
        try {
            InstalledTitle.parse(regionSfo("CUSA00093", eu));
            fail("Conflicting region fields must not be accepted");
        } catch (InstalledTitle.Conflict expected) {}
        try {
            InstalledTitle.parse(("prefix " + eu).getBytes(StandardCharsets.US_ASCII));
            fail("A text occurrence is not valid PSF metadata");
        } catch (IOException expected) {}
        Path folder = Files.createDirectories(installed.resolve("eu-content-id"));
        Files.write(folder.resolve("game000.dat"), BASE_ARCHIVE.getBytes(StandardCharsets.UTF_8));
        Files.write(folder.resolve("eboot.bin"), BASE_EXECUTABLE.getBytes(StandardCharsets.UTF_8));
        Files.createDirectories(folder.resolve("sce_sys"));
        Files.write(folder.resolve("sce_sys/param.sfo"), regionSfo(null, eu));
        Uri target = Uri.fromFile(folder.toFile());
        PkgInstaller.checkBaseRegion(context, target, "CUSA00003");
        try {
            PkgInstaller.checkBaseRegion(context, target, "CUSA00093");
            fail("A US update cannot be applied to the EU base");
        } catch (IOException expected) { assertTrue(expected.getMessage().contains("mesma região")); }
        Files.write(folder.resolve("param.sfo"), regionSfo("CUSA00093", us));
        try {
            PkgInstaller.checkBaseRegion(context, target, "CUSA00003");
            fail("Two conflicting metadata files cannot be accepted");
        } catch (IOException expected) { assertTrue(expected.getMessage().contains("conflitantes")); }
        Files.delete(folder.resolve("param.sfo"));
        Uri update = fixture("driveclub-eu-update-test.pkg");
        PkgInstaller.Plan plan = PkgInstaller.inspect(context, update);
        assertEquals("CUSA00003", plan.titleId);
        try {
            PkgInstaller.installInto(context, update, plan, target, (done, total, path) -> true);
            fail("The synthetic executable must still fail the version validation");
        } catch (IOException expected) {
            assertTrue(expected.toString(), expected.getMessage().contains("eboot") ||
                    expected.getMessage().contains("ELF") || expected.getMessage().contains("SELF"));
        }
        assertEquals(BASE_EXECUTABLE, read(folder.resolve("eboot.bin")));
        assertEquals(BASE_ARCHIVE, read(folder.resolve("game000.dat")));
        assertFalse(Files.exists(folder.resolve("update-only.bin")));
    }

    public void testDirectUpdateRestoresBaseAfterInvalidEboot() throws Exception {
        PkgInstaller.Result base = installFixture("driveclub-base-test.pkg", false, "01.00");
        library.publish(base, log, () -> false);
        Uri target = library.folder(GameLibrary.BASE);
        Uri source = fixture("driveclub-update-test.pkg");
        PkgInstaller.Plan plan = PkgInstaller.inspect(context, source);
        Set<String> files = installedPaths();
        try {
            PkgInstaller.installInto(context, source, plan, target,
                    (done, total, name) -> true);
            fail("The synthetic update eboot must fail the build check");
        } catch (IOException expected) {
            assertTrue(expected.toString(), expected.getMessage().contains("eboot") ||
                    expected.getMessage().contains("ELF") || expected.getMessage().contains("SELF"));
        }
        assertEquals(files, installedPaths());
        assertEquals(BASE_EXECUTABLE, read(base.root.resolve("eboot.bin")));
        assertEquals(BASE_ARCHIVE, read(base.root.resolve("game000.dat")));
        assertEquals(target, library.folder(GameLibrary.BASE));
        assertEquals(SAVE, read(save));
        assertFalse(library.recoverMergedUpdate(log));
    }

    public void testUnavailableOverlayUsesTheVerifiedExecutableInTheBaseFolder() throws Exception {
        Path combined = Files.createDirectories(installed.resolve("combined"));
        Path overlay = Files.createDirectories(installed.resolve("old-update"));
        Uri base = Uri.fromFile(combined.toFile()), update = Uri.fromFile(overlay.toFile());
        java.nio.ByteBuffer elf = java.nio.ByteBuffer.allocate(512).order(java.nio.ByteOrder.LITTLE_ENDIAN);
        elf.put(new byte[]{0x7f, 'E', 'L', 'F', 2, 1, 1});
        elf.putShort(18, (short) 62).putLong(32, 64).putShort(54, (short) 56).putShort(56, (short) 1);
        elf.putInt(64, 1).putInt(68, 5).putLong(96, 512).putLong(104, 512);
        elf.position(256);
        elf.put("PM.01.28.1.2".getBytes(StandardCharsets.US_ASCII));
        Files.write(combined.resolve("eboot.bin"), elf.array());
        SharedPreferences selection = context.getSharedPreferences("game-library", Context.MODE_PRIVATE);
        assertTrue(selection.edit().putString(GameLibrary.BASE, base.toString())
                .putString(GameLibrary.UPDATE, update.toString()).commit());
        System.loadLibrary("driveclub_android");
        assertEquals(base, library.recoverBootSource(base, log));
        assertTrue(library.matches(base, base));
        assertTrue(library.canRestorePrevious());
        assertEquals(SAVE, read(save));
    }

    public void testSaveBackupRoundTripAndRejectedImportPreserveProgress() throws Exception {
        Path user = SaveBackup.userDirectory(context);
        ByteArrayOutputStream backup = new ByteArrayOutputStream();
        SaveBackup.exportTo(user, backup);
        Files.write(save, "newer session".getBytes(StandardCharsets.UTF_8));
        try {
            SaveBackup.importFrom(user, new java.io.ByteArrayInputStream(new byte[]{1, 2, 3}));
            fail("An invalid backup must be rejected before replacing any files");
        } catch (IOException expected) {
            assertEquals("newer session", read(save));
        }
        SaveBackup.importFrom(user, new java.io.ByteArrayInputStream(backup.toByteArray()));
        assertEquals(SAVE, read(save));
        assertEquals("newer session", read(user.resolve(".savedata.previous/CUSA00093/progress.dat")));
    }

    public void testUnifiedFolderNeedsNoSeparateUpdateAndUsesTheSameRuntimeAccess() throws Exception {
        Path merged = Files.createDirectories(installed.resolve("unified-fixture"));
        Files.write(merged.resolve("game000.dat"), BASE_ARCHIVE.getBytes(StandardCharsets.UTF_8));
        Files.write(merged.resolve("eboot.bin"), UPDATE_EXECUTABLE.getBytes(StandardCharsets.UTF_8));
        Files.write(merged.resolve("update-only.bin"), UPDATE_PAYLOAD.getBytes(StandardCharsets.UTF_8));
        Uri folder = Uri.fromFile(merged.toFile());
        // Arrange the persisted state of a previously selected, already merged folder.
        // This test stays within installed/ to satisfy the file-URI boundary; the
        // optional-update logic is shared with SAF folders selected by the launcher.
        assertTrue(context.getSharedPreferences("game-library", Context.MODE_PRIVATE).edit()
                .putString(GameLibrary.BASE, folder.toString()).remove(GameLibrary.UPDATE).commit());
        assertEquals(folder, library.folder(GameLibrary.BASE));
        assertNull(library.folder(GameLibrary.UPDATE));
        assertEquals(folder, library.effectiveUpdate());
        assertTrue(library.matches(folder, folder));

        try (RuntimeFiles explicit = new RuntimeFiles(context, folder, library.effectiveUpdate());
             RuntimeFiles optional = new RuntimeFiles(context, folder, null)) {
            for (RuntimeFiles files : new RuntimeFiles[]{explicit, optional}) {
                assertEquals(UPDATE_EXECUTABLE, read(files, "eboot.bin"));
                assertEquals(BASE_ARCHIVE, read(files, "game000.dat"));
                assertEquals(UPDATE_PAYLOAD, read(files, "update-only.bin"));
                assertEquals(BASE_ARCHIVE.getBytes(StandardCharsets.UTF_8).length, files.statFile("game000.dat")[0]);
                assertTrue(Arrays.asList(files.listFiles("")).contains("f:game000.dat"));
            }
        }
        assertEquals(SAVE, read(save));
    }

    private void assertPublishedUnchanged(Map<String, ?> preferences, Set<String> existing, PkgInstaller.Result base) throws Exception {
        assertEquals(preferences, context.getSharedPreferences("game-library", Context.MODE_PRIVATE).getAll());
        assertEquals("Only unpublished staging may be removed", existing, installedPaths());
        assertEquals(UPDATE_EXECUTABLE, read(base.root.resolve("eboot.bin")));
        assertEquals(BASE_ARCHIVE, read(base.root.resolve("game000.dat")));
        assertMerged();
        assertEquals(SAVE, read(save));
        noStaging();
    }

    private void assertMerged() throws Exception {
        try (RuntimeFiles files = new RuntimeFiles(context, library.folder(GameLibrary.BASE), library.effectiveUpdate())) {
            assertEquals(UPDATE_EXECUTABLE, read(files, "eboot.bin"));
            assertEquals(BASE_ARCHIVE, read(files, "game000.dat"));
            assertEquals(UPDATE_PAYLOAD, read(files, "update-only.bin"));
            Set<String> listing = new HashSet<>(Arrays.asList(files.listFiles("")));
            assertTrue(listing.contains("f:eboot.bin"));
            assertTrue(listing.contains("f:game000.dat"));
            assertTrue(listing.contains("f:update-only.bin"));
        }
    }

    private PkgInstaller.Result installFixture(String asset, boolean update, String version) throws Exception {
        Uri source = fixture(asset);
        PkgInstaller.Plan plan = PkgInstaller.inspect(context, source);
        assertEquals("CUSA00093", plan.titleId);
        assertEquals(version, plan.version);
        assertEquals(update, plan.isUpdate);
        assertTrue(plan.packageBytes > 0 && plan.extractedBytes > 0);
        AtomicLong progress = new AtomicLong();
        PkgInstaller.Result result = PkgInstaller.install(context, source, plan, (done, total, path) -> {
            progress.set(Math.max(progress.get(), done));
            return true;
        });
        assertEquals(plan.extractedBytes, progress.get());
        assertEquals(plan.extractedBytes, result.extractedBytes);
        assertEquals(version, result.version);
        assertEquals(update, result.isUpdate);
        assertTrue(result.root.startsWith(installed));
        assertTrue(Files.isDirectory(result.root));
        return result;
    }

    private Uri fixture(String asset) throws IOException {
        Path copy = context.getCacheDir().toPath().resolve(asset);
        if (!Files.exists(copy)) {
            try (InputStream source = getInstrumentation().getContext().getAssets().open(asset)) {
                Files.copy(source, copy);
            }
        }
        return Uri.fromFile(copy.toFile());
    }
    private static String read(Path file) throws IOException {
        return new String(Files.readAllBytes(file), StandardCharsets.UTF_8);
    }
    private static String read(RuntimeFiles files, String path) throws IOException {
        try (InputStream input = files.openInput(path); ByteArrayOutputStream output = new ByteArrayOutputStream()) {
            byte[] data = new byte[4096];
            int count;
            while ((count = input.read(data)) != -1) output.write(data, 0, count);
            return new String(output.toByteArray(), StandardCharsets.UTF_8);
        }
    }
    private Set<String> installedPaths() throws IOException {
        Set<String> paths = new TreeSet<>();
        if (Files.exists(installed)) try (Stream<Path> entries = Files.walk(installed)) {
            entries.skip(1).forEach(path -> paths.add(installed.relativize(path).toString()));
        }
        return paths;
    }
    private void noStaging() throws IOException {
        for (String path : installedPaths()) assertFalse("Unpublished staging remains: " + path, path.startsWith(".pkg-staging-"));
    }
    private static void deleteTree(Path root) throws IOException {
        if (!Files.exists(root)) return;
        Files.walkFileTree(root, new SimpleFileVisitor<Path>() {
            @Override public FileVisitResult visitFile(Path file, BasicFileAttributes attributes) throws IOException {
                Files.delete(file); return FileVisitResult.CONTINUE;
            }
            @Override public FileVisitResult postVisitDirectory(Path directory, IOException failure) throws IOException {
                if (failure != null) throw failure;
                Files.delete(directory); return FileVisitResult.CONTINUE;
            }
        });
    }

    private static final class IsolatedContext extends ContextWrapper {
        private final Path root;
        private final String namespace = "package_sources_test_" + UUID.randomUUID() + "_";
        private final Set<String> preferences = new HashSet<>();
        IsolatedContext(Context base, Path root) throws IOException {
            super(base); this.root = root;
            Files.createDirectories(root.resolve("no-backup"));
            Files.createDirectories(root.resolve("files"));
            Files.createDirectories(root.resolve("cache"));
        }
        @Override public Context getApplicationContext() { return this; }
        @Override public File getDataDir() { return root.toFile(); }
        @Override public File getNoBackupFilesDir() { return root.resolve("no-backup").toFile(); }
        @Override public File getFilesDir() { return root.resolve("files").toFile(); }
        @Override public File getCacheDir() { return root.resolve("cache").toFile(); }
        @Override public SharedPreferences getSharedPreferences(String name, int mode) {
            String isolated = namespace + name;
            preferences.add(isolated);
            return getBaseContext().getSharedPreferences(isolated, mode);
        }
        void removeTestPreferences() {
            for (String name : preferences) getBaseContext().deleteSharedPreferences(name);
            preferences.clear();
        }
    }
}
