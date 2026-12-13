package org.driveclub.port;

import android.content.Context;
import android.content.ContextWrapper;
import android.content.SharedPreferences;
import android.net.Uri;
import android.os.Build;
import android.test.InstrumentationTestCase;
import java.io.ByteArrayInputStream;
import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.IOException;
import java.io.InputStream;
import java.io.InterruptedIOException;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Collections;
import java.util.HashSet;
import java.util.List;
import java.util.Set;
import java.util.UUID;
import java.util.zip.ZipEntry;
import java.util.zip.ZipOutputStream;

/** Synthetic ELF/ZIP data only. Fixtures are never handed to the native loader. */
public final class DriverManagerTest extends InstrumentationTestCase {
    private Path sandbox;
    private TestContext context;
    private DriverStorage store;
    private String fallback;

    @Override protected void setUp() throws Exception {
        super.setUp();
        sandbox = Files.createTempDirectory(getInstrumentation().getTargetContext().getCacheDir().toPath(), "driver-tests-");
        context = new TestContext(getInstrumentation().getTargetContext(), sandbox);
        fallback = BuildConfig.GAME_RUNTIME ? DriverManager.TURNIP : DriverManager.SYSTEM;
        store = storage();
    }
    @Override protected void tearDown() throws Exception {
        try { if (context != null) context.clear(); if (sandbox != null) DriverStorage.removeTree(sandbox); }
        finally { super.tearDown(); }
    }
    public void testBundledDriverUpgrade() throws Exception {
        Path root = context.getNoBackupFilesDir().toPath().resolve("graphics-drivers");
        Files.createDirectories(root);
        Files.write(root.resolve("selection"), "turnip-v39-patched".getBytes(StandardCharsets.UTF_8));
        assertEquals("turnip-27-r3", store.selected());
        Files.write(root.resolve("selection"), "system".getBytes(StandardCharsets.UTF_8));
        assertEquals(DriverManager.SYSTEM, store.selected());
    }
    private DriverStorage storage() {
        return new DriverStorage(context.getNoBackupFilesDir().toPath().resolve("graphics-drivers"),
                Build.VERSION.SDK_INT, fallback, null, new HashSet<>(Collections.singletonList("libc.so")));
    }
    private DriverPackage.Info install(byte[] zip) throws IOException { return store.install(new ByteArrayInputStream(zip)); }

    public void testCatalogImportPersistenceDependenciesAndIdenticalReinstall() throws Exception {
        assertEquals(fallback, DriverManager.selected(context));
        assertEquals(2, DriverManager.list(context).size());
        byte[] zip = zip(new Part("package/", null),
                new Part("package/meta.json", metadata("Fixture Driver", "driver.so", 26)),
                new Part("package/driver.so", elf("original-name.so", "dependency.so")),
                new Part("package/dependency.so", elf("dependency.so", "libc.so")));
        Path source = sandbox.resolve("selected-driver.zip"); Files.write(source, zip);
        DriverManager.Driver driver = DriverManager.importDriver(context, Uri.fromFile(source.toFile()), new PortLog(context));
        assertTrue(driver.imported); assertEquals("Fixture Driver", driver.name); assertEquals(26, driver.minApi);
        assertEquals("driver.so", driver.libraryName); assertTrue(driver.archiveSha256.matches("[a-f0-9]{64}"));
        assertEquals("Importing must not change the current choice", fallback, DriverManager.selected(context));
        assertEquals(3, DriverManager.list(context).size());
        assertTrue(Files.isRegularFile(store.root.resolve(driver.id).resolve("dependency.so")));
        store.select(driver.id);
        assertEquals(driver.id, storage().selected()); // new store/process view, no SharedPreferences cache
        assertEquals(driver.id, DriverManager.selected(context));
        assertEquals("Fixture Driver", DriverManager.label(context, driver.id));
        DriverPackage.Info repeated = install(zip);
        assertEquals(driver.id, repeated.id); assertEquals(1, store.list().size());
        assertEquals(driver.id, storage().selected());
        byte[] newer = basic("Fixture Driver 2", "driver.so");
        DriverPackage.Info second = install(newer);
        assertFalse(driver.id.equals(second.id)); assertEquals(2, store.list().size());
        assertEquals("A different ZIP must not silently replace the selected package", driver.id, store.selected());
        assertTrue(new String(new PortLog(context).snapshot(), StandardCharsets.UTF_8).contains(driver.librarySha256));
        // Import the real bundled archive through the same URI-facing API. This
        // validates ZIP metadata, GNU-hash/HAL parsing and its packaged dependencies,
        // without loading ARM64 code in the x86_64 launcher emulator.
        Path realArchive = sandbox.resolve("turnip-27-r3.zip");
        try (InputStream input = context.getAssets().open("drivers/turnip-27-r3/driver.zip")) {
            Files.copy(input, realArchive);
        }
        DriverManager.Driver real = DriverManager.importDriver(context, Uri.fromFile(realArchive.toFile()), new PortLog(context));
        assertEquals(DriverManager.TURNIP_LABEL, real.name);
        assertEquals("libvulkan_freedreno.so", real.libraryName);
        assertEquals(28, real.minApi); assertTrue(real.imported);
        assertEquals("3a3da776b614550fe8822363bfe7bacca8bc22a5e743d221c196333a54a07add", real.archiveSha256);
        assertEquals("4d09d8615018c431896d192fff3fdd770356626e4e2273451df8829e6f637864", real.librarySha256);
        assertEquals(5, DriverManager.list(context).size());
        assertEquals("Importing the included ZIP also leaves selection untouched", driver.id, DriverManager.selected(context));
        if (!BuildConfig.GAME_RUNTIME) assertFalse(real.available);
        noStaging();
    }

    public void testMalformedUnsafeDuplicateAndOversizedZipKeepPublishedState() throws Exception {
        DriverPackage.Info good = install(basic("Existing", "driver.so")); store.select(good.id);
        reject(new byte[]{1, 2, 3}, good.id);
        reject(zip(new Part("driver.so", elf("driver.so"))), good.id); // no metadata
        for (String unsafe : new String[]{"../escape", "/absolute", "dir/../../escape", "dir\\escape", "C:/escape", ".driveclub-record.json"}) {
            reject(zip(new Part("meta.json", metadata("Bad", "driver.so", 28)),
                    new Part("driver.so", elf("driver.so")), new Part(unsafe, new byte[]{1})), good.id);
        }
        byte[] duplicate = zip(new Part("meta.json", metadata("Duplicate", "one.so", 28)),
                new Part("one.so", elf("one.so")), new Part("two.so", elf("two.so")));
        replace(duplicate, "two.so", "one.so");
        reject(duplicate, good.id);
        reject(zip(new Part("meta.json", new byte[DriverPackage.MAX_METADATA_BYTES + 1]),
                new Part("driver.so", elf("driver.so"))), good.id);
        List<Part> many = new ArrayList<>();
        many.add(new Part("meta.json", metadata("Many", "driver.so", 28)));
        many.add(new Part("driver.so", elf("driver.so")));
        for (int i = 0; i < DriverPackage.MAX_ENTRIES; ++i) many.add(new Part("doc" + i, new byte[]{1}));
        reject(zip(many.toArray(new Part[0])), good.id);
        byte[] excessive = basic("Too big", "driver.so");
        // Inflate only the central-directory declared size; no giant fixture allocation.
        for (int i = 0; i + 46 < excessive.length; ++i) if (littleInt(excessive, i) == 0x02014b50) {
            ByteBuffer.wrap(excessive).order(ByteOrder.LITTLE_ENDIAN).putInt(i + 24, (int) DriverPackage.MAX_FILE_BYTES + 1); break;
        }
        reject(excessive, good.id);
        assertFalse(Files.exists(sandbox.resolve("escape")));
        assertFalse(Files.exists(store.root.resolve("escape")));
    }

    public void testQualcomm891VendorLayout() throws Exception {
        String json = "{\"name\":\"Qualcomm v891.17\",\"vendor\":\"Qualcomm\",\"minApi\":28,"
                + "\"libraryName\":\"vendor/lib64/hw/vulkan.adreno.so\"}";
        byte[] metadata = json.getBytes(java.nio.charset.StandardCharsets.UTF_8);
        String mapper = "vendor.qti.hardware.display.mapper@4.0.so";
        DriverPackage.Info info = install(zip(new Part("meta.json", metadata),
                new Part("vendor/lib64/hw/vulkan.adreno.so",
                        elf("vulkan.adreno.so", "libgsl.so", mapper, "libc++.so")),
                new Part("vendor/lib64/libgsl.so", elf("libgsl.so", "libc.so")),
                new Part("vendor/lib64/" + mapper, elf(mapper)),
                new Part("vendor/lib64/libc++.so", elf("libc++.so", "libc.so"))));
        assertEquals("vulkan.adreno.so", info.metadata.libraryName);
        assertTrue(info.files.containsKey("libgsl.so"));
        assertTrue(info.files.containsKey(mapper));
        assertTrue(info.files.containsKey("libc++.so"));
        assertEquals(Arrays.asList("libgsl.so", mapper, "libc++.so"),
                DriverElf.inspect(store.root.resolve(info.id).resolve("vulkan.adreno.so"), true).needed);
        DriverPackage.verify(store.root.resolve(info.id), info);
        reject(zip(new Part("meta.json", metadata),
                new Part("vendor/lib64/hw/vulkan.adreno.so", elf("vulkan.adreno.so")),
                new Part("vulkan.adreno.so", elf("vulkan.adreno.so"))), store.selected());
        noStaging();
    }

    public void testApiElfAndMissingDependencyValidationPreserveSelection() throws Exception {
        DriverPackage.Info good = install(basic("Existing", "driver.so")); store.select(good.id);
        reject(zip(new Part("meta.json", metadata("Future", "driver.so", Build.VERSION.SDK_INT + 1)),
                new Part("driver.so", elf("driver.so"))), good.id);
        reject(zip(new Part("meta.json", metadata("Zero", "driver.so", 0)),
                new Part("driver.so", elf("driver.so"))), good.id);
        for (int kind = 0; kind < 7; ++kind) {
            byte[] invalid = elf("driver.so"); ByteBuffer data = ByteBuffer.wrap(invalid).order(ByteOrder.LITTLE_ENDIAN);
            if (kind == 0) invalid[0] = 0;
            else if (kind == 1) invalid[4] = 1;
            else if (kind == 2) invalid[5] = 2;
            else if (kind == 3) data.putShort(18, (short) 62); // x86-64
            else if (kind == 4) data.putLong(32, Long.MAX_VALUE);
            else if (kind == 5) data.putLong(64 + 32, invalid.length + 1L);
            else replace(invalid, "HMI", "BAD");
            reject(zip(new Part("meta.json", metadata("Invalid ELF", "driver.so", 28)), new Part("driver.so", invalid)), good.id);
        }
        reject(zip(new Part("meta.json", metadata("Missing dep", "driver.so", 28)),
                new Part("driver.so", elf("driver.so", "libdoesnotexist.so"))), good.id);
        byte[] unsafe = zip(new Part("meta.json", metadata("Unsafe dep", "driver.so", 28)),
                new Part("driver.so", elf("driver.so", "../bad.so")));
        try {
            install(unsafe);
            fail("Accepted a dependency containing a path");
        } catch (IOException expected) {
            assertTrue(expected.getMessage().contains("driver.so"));
            assertTrue(expected.getMessage().contains("../bad.so"));
        }
        assertEquals(good.id, store.selected());
        noStaging();
        reject(zip(new Part("meta.json", metadata("Nested dep", "driver.so", 28)),
                new Part("driver.so", elf("driver.so", "dependency.so")),
                new Part("lib/dependency.so", elf("dependency.so"))), good.id);
        // The standard metadata may rename a HAL library; its SONAME need not match.
        DriverPackage.Info renamed = install(zip(new Part("meta.json", metadata("Old API valid", "renamed.so", 26)),
                new Part("renamed.so", elf("original.so"))));
        assertEquals(26, renamed.metadata.minApi); assertEquals(good.id, store.selected());
        noStaging();
    }

    public void testRemovalReimportRepairAndInterruptedInstallRespectLeases() throws Exception {
        byte[] zip = basic("Lease fixture", "driver.so");
        DriverPackage.Info info = install(zip); Path directory = store.root.resolve(info.id);
        store.select(info.id);
        try (DriverStorage.Lease lease = store.lease(info.id)) {
            DriverManager.remove(context, info.id, new PortLog(context));
            assertEquals(fallback, store.selected()); assertEquals(0, store.list().size());
            assertTrue("Keep files for a retained loader", Files.isRegularFile(directory.resolve("driver.so")));
            assertEquals(info.id, install(zip).id);
            assertEquals(1, store.list().size()); assertEquals(fallback, store.selected());
            assertEquals(info.librarySha256, DriverPackage.hash(directory.resolve("driver.so")));
            Files.write(directory.resolve("driver.so"), new byte[]{1});
            try { install(zip); fail("A loaded installation cannot be replaced in place"); }
            catch (IOException expected) { assertTrue(expected.getMessage().contains("em uso")); }
            Files.write(directory.resolve("driver.so"), elf("driver.so"));
            store.select(info.id); store.remove(info.id);
            assertTrue(Files.isDirectory(directory));
        }
        assertEquals(0, storage().list().size()); assertFalse(Files.exists(directory));
        info = install(zip); store.select(info.id);
        Files.write(directory.resolve("driver.so"), new byte[]{1});
        assertEquals(info.id, install(zip).id); // repair only when no process holds a lease
        assertEquals(info.librarySha256, DriverPackage.hash(directory.resolve("driver.so")));
        assertEquals(info.id, storage().selected());
        for (String protectedId : new String[]{DriverManager.TURNIP, DriverManager.SYSTEM}) {
            try { store.remove(protectedId); fail("Built-in/system drivers are not removable"); }
            catch (IOException expected) { assertEquals(info.id, store.selected()); }
        }
        Files.createDirectories(store.root.resolve(".install-interrupted/payload"));
        Files.write(store.root.resolve(".install-interrupted/payload/partial"), new byte[]{1});
        install(zip); noStaging();
        final byte[] source = zip;
        try {
            store.install(new InputStream() {
                int at;
                @Override public int read() throws IOException { throw new UnsupportedOperationException(); }
                @Override public int read(byte[] bytes, int offset, int length) throws IOException {
                    if (at != 0) throw new InterruptedIOException("fixture cancellation");
                    int count = Math.min(32, source.length); System.arraycopy(source, 0, bytes, offset, count); at += count; return count;
                }
            });
            fail("Interrupted staging must not publish");
        } catch (InterruptedIOException expected) { assertEquals(info.id, store.selected()); }
        assertEquals(1, store.list().size()); noStaging();
    }

    public void testRunpathPreparationPreservesCodeDependenciesHashesAndReinstall() throws Exception {
        DriverPackage.Info previous = install(basic("Previously selected", "driver.so"));
        store.select(previous.id);
        String[] paths = {"/home/builder/mesa/build", "$ORIGIN:/usr/lib", "${ORIGIN}/../lib",
                "/data/data/com.termux/files/usr/lib", "$ORIGIN/../../outside", ":", "dependency.so"};
        for (int i = 0; i < paths.length; ++i) {
            // The final case shares the RUNPATH string with DT_NEEDED: changing
            // bytes in .dynstr instead of the dynamic entry would break linkage.
            byte[] main = searchPaths(elf("driver.so", "dependency.so"), paths[i]);
            byte[] dependency = searchPaths(elf("dependency.so", "libc.so"), "$ORIGIN:/system/lib64");
            byte[] archive = zip(new Part("meta.json", metadata("Search paths " + i, "driver.so", 28)),
                    new Part("driver.so", main), new Part("dependency.so", dependency));
            Path input = sandbox.resolve("search-paths-" + i + ".zip"); Files.write(input, archive);
            DriverManager.Driver driver = DriverManager.importDriver(context, Uri.fromFile(input.toFile()), new PortLog(context));
            DriverPackage.Info installed = store.read(driver.id);
            Path directory = store.root.resolve(driver.id), mainPath = directory.resolve("driver.so");
            assertEquals(previous.id, store.selected());
            assertTrue(Arrays.equals(archive, Files.readAllBytes(input)));
            assertEquals(DriverPackage.hash(input), installed.archiveSha256);
            assertEquals(2, installed.originalLibraries.size());
            assertEquals(hash(main), installed.originalLibraries.get("driver.so"));
            assertEquals(hash(dependency), installed.originalLibraries.get("dependency.so"));
            assertEquals(DriverPackage.hash(mainPath), installed.librarySha256);
            assertFalse(installed.librarySha256.equals(installed.originalLibraries.get("driver.so")));
            assertEquals(Collections.singletonList("dependency.so"), DriverElf.inspect(mainPath, true).needed);
            assertEquals("driver.so", DriverElf.inspect(mainPath, true).soname);
            assertOnlySearchIndicesChanged(main, Files.readAllBytes(mainPath));
            assertOnlySearchIndicesChanged(dependency, Files.readAllBytes(directory.resolve("dependency.so")));
            DriverPackage.verify(directory, installed);
            try (DriverStorage.Lease lease = store.lease(driver.id)) {
                assertEquals(driver.id, install(archive).id); // no rewrite of a loaded installation
                assertEquals(installed.originalLibraries, store.read(driver.id).originalLibraries);
                assertEquals(installed.librarySha256, DriverPackage.hash(mainPath));
            }
        }
        String log = new String(new PortLog(context).snapshot(), StandardCharsets.UTF_8);
        assertTrue(log.contains("RPATH/RUNPATH preparado para busca no diretório privado"));
        assertTrue(log.contains("ELF original SHA-256")); assertTrue(log.contains("ELF instalado SHA-256"));
        // Malformed dynamic indexes/mappings remain errors and never publish.
        byte[] malformed = searchPaths(elf("driver.so"), "/build/host");
        ByteBuffer b = ByteBuffer.wrap(malformed).order(ByteOrder.LITTLE_ENDIAN);
        b.putLong(256 + 6 * 16 + 8, Long.MAX_VALUE);
        reject(zip(new Part("meta.json", metadata("Invalid path index", "driver.so", 28)), new Part("driver.so", malformed)), previous.id);
        malformed = searchPaths(elf("driver.so"), "/build/host"); malformed[1024] = 1;
        reject(zip(new Part("meta.json", metadata("Invalid empty string", "driver.so", 28)), new Part("driver.so", malformed)), previous.id);
        malformed = searchPaths(elf("driver.so"), "/build/host");
        ByteBuffer.wrap(malformed).order(ByteOrder.LITTLE_ENDIAN).putLong(136, 264);
        reject(zip(new Part("meta.json", metadata("Invalid dynamic mapping", "driver.so", 28)), new Part("driver.so", malformed)), previous.id);
        noStaging();
    }

    public void testActivationPublishesOnlyAfterValidationAndRollsBackOnFailure() throws Exception {
        DriverPackage.Info first = install(basic("First", "driver.so"));
        DriverPackage.Info second = install(basic("Second", "driver.so")); store.select(first.id);
        List<String> configured = new ArrayList<>();
        try {
            DriverManager.activateSelection(first.id, second.id, id -> {
                configured.add(id); if (id.equals(second.id)) throw new IOException("vkCreateInstance rejected driver");
            }, store::select);
            fail("Native validation failure must not publish");
        } catch (IOException expected) {
            assertEquals(Arrays.asList(second.id, first.id), configured);
            assertEquals(first.id, storage().selected());
        }
        configured.clear();
        try {
            DriverManager.activateSelection(first.id, second.id, configured::add, id -> { throw new IOException("commit failed"); });
            fail("Selection write failure must restore the previous loader");
        } catch (IOException expected) {
            assertEquals(Arrays.asList(second.id, first.id), configured);
            assertEquals(first.id, storage().selected());
        }
        try {
            DriverManager.activateSelection(first.id, second.id, id -> { throw new IOException("loader failed"); }, store::select);
            fail("A restoration error must be reported");
        } catch (IOException expected) { assertEquals(1, expected.getSuppressed().length); }
        DriverManager.activateSelection(first.id, second.id, id -> {
            assertEquals("Do not publish before validating", first.id, store.selected());
        }, store::select);
        assertEquals(second.id, DriverManager.selected(context));
        assertEquals(second.id, storage().selected());
    }

    private void reject(byte[] archive, String selected) throws Exception {
        int existing = store.list().size();
        try { install(archive); fail("Malformed/unusable driver must be rejected"); }
        catch (IOException expected) { assertEquals(selected, store.selected()); assertEquals(existing, store.list().size()); }
        noStaging();
    }
    private void noStaging() throws IOException {
        if (!Files.exists(store.root)) return;
        try (java.util.stream.Stream<Path> paths = Files.list(store.root)) {
            assertFalse(paths.anyMatch(path -> path.getFileName().toString().startsWith(".install-")));
        }
    }
    private static final class Part { final String name; final byte[] bytes; Part(String name, byte[] bytes) { this.name = name; this.bytes = bytes; } }
    private static byte[] zip(Part... parts) throws IOException {
        ByteArrayOutputStream bytes = new ByteArrayOutputStream();
        try (ZipOutputStream output = new ZipOutputStream(bytes)) {
            for (Part part : parts) {
                output.putNextEntry(new ZipEntry(part.name));
                if (part.bytes != null) output.write(part.bytes);
                output.closeEntry();
            }
        }
        return bytes.toByteArray();
    }
    private static byte[] basic(String name, String library) throws IOException {
        return zip(new Part("meta.json", metadata(name, library, 28)), new Part(library, elf(library)));
    }
    private static byte[] metadata(String name, String library, int api) {
        return ("{\"schemaVersion\":1,\"name\":\"" + name + "\",\"description\":\"Synthetic driver fixture\","
                + "\"author\":\"Test\",\"packageVersion\":\"1\",\"vendor\":\"Test\",\"driverVersion\":\"1.0\","
                + "\"minApi\":" + api + ",\"libraryName\":\"" + library + "\"}").getBytes(StandardCharsets.UTF_8);
    }
    private static int littleInt(byte[] data, int offset) { return ByteBuffer.wrap(data).order(ByteOrder.LITTLE_ENDIAN).getInt(offset); }
    private static String hash(byte[] data) throws Exception {
        byte[] digest = java.security.MessageDigest.getInstance("SHA-256").digest(data);
        StringBuilder value = new StringBuilder();
        for (byte b : digest) value.append(String.format(java.util.Locale.ROOT, "%02x", b & 255));
        return value.toString();
    }
    private static byte[] searchPaths(byte[] data, String path) {
        ByteBuffer b = ByteBuffer.wrap(data).order(ByteOrder.LITTLE_ENDIAN);
        int size = (int) b.getLong(256 + 16 + 8), index = -1;
        byte[] search = (path + "\0").getBytes(StandardCharsets.UTF_8);
        for (int i = 0; i + search.length <= size; ++i) {
            boolean same = true;
            for (int j = 0; j < search.length; ++j) same &= data[1024 + i + j] == search[j];
            if (same) { index = i; break; }
        }
        if (index < 0) {
            index = size; System.arraycopy(search, 0, data, 1024 + size, search.length);
            b.putLong(256 + 16 + 8, size + search.length);
        }
        int at = 256;
        while (b.getLong(at) != 0) at += 16;
        for (long tag : new long[]{15, 29}) {
            b.putLong(at, tag); b.putLong(at + 8, index); at += 16;
        }
        b.putLong(at, 0); b.putLong(at + 8, 0);
        b.putLong(120 + 32, at + 16 - 256); b.putLong(120 + 40, at + 16 - 256);
        return data;
    }
    private static void assertOnlySearchIndicesChanged(byte[] before, byte[] after) {
        assertEquals(before.length, after.length);
        byte[] expected = before.clone(); ByteBuffer b = ByteBuffer.wrap(expected).order(ByteOrder.LITTLE_ENDIAN);
        for (int at = 256; b.getLong(at) != 0; at += 16)
            if (b.getLong(at) == 15 || b.getLong(at) == 29) b.putLong(at + 8, 0);
        assertTrue("Only RPATH/RUNPATH string indexes may change", Arrays.equals(expected, after));
    }
    private static void replace(byte[] bytes, String from, String to) {
        byte[] a = from.getBytes(StandardCharsets.UTF_8), b = to.getBytes(StandardCharsets.UTF_8);
        if (a.length != b.length) throw new IllegalArgumentException();
        for (int i = 0; i + a.length <= bytes.length; ++i) {
            boolean same = true; for (int j = 0; j < a.length; ++j) same &= bytes[i + j] == a[j];
            if (same) System.arraycopy(b, 0, bytes, i, b.length);
        }
    }
    private static byte[] elf(String soname, String... needed) throws IOException {
        // Valid structural AArch64 ET_DYN with an exported HAL symbol, never executable test code.
        ByteBuffer b = ByteBuffer.allocate(2048).order(ByteOrder.LITTLE_ENDIAN);
        b.putInt(0, 0x464c457f); b.put(4, (byte) 2); b.put(5, (byte) 1); b.put(6, (byte) 1);
        b.putShort(16, (short) 3); b.putShort(18, (short) 183); b.putInt(20, 1); b.putLong(32, 64);
        b.putShort(52, (short) 64); b.putShort(54, (short) 56); b.putShort(56, (short) 2);
        b.putInt(64, 1); b.putInt(68, 5); b.putLong(64 + 32, 2048); b.putLong(64 + 40, 2048); b.putLong(64 + 48, 4096);
        b.putInt(120, 2); b.putInt(124, 6); b.putLong(128, 256); b.putLong(136, 256);
        b.putLong(120 + 32, (7 + needed.length) * 16L); b.putLong(120 + 40, (7 + needed.length) * 16L); b.putLong(120 + 48, 8);
        ByteArrayOutputStream strings = new ByteArrayOutputStream(); strings.write(new byte[]{0, 'H', 'M', 'I', 0});
        int own = strings.size(); strings.write(soname.getBytes(StandardCharsets.UTF_8)); strings.write(0);
        List<Integer> offsets = new ArrayList<>();
        for (String name : needed) { offsets.add(strings.size()); strings.write(name.getBytes(StandardCharsets.UTF_8)); strings.write(0); }
        int at = 256;
        for (long[] tag : new long[][]{{5, 1024}, {10, strings.size()}, {14, own}, {6, 1536}, {11, 24}, {4, 768}}) {
            b.putLong(at, tag[0]); b.putLong(at + 8, tag[1]); at += 16;
        }
        for (int offset : offsets) { b.putLong(at, 1); b.putLong(at + 8, offset); at += 16; }
        b.putLong(at, 0); b.putLong(at + 8, 0);
        b.putInt(768, 1); b.putInt(772, 2); b.putInt(776, 1);
        System.arraycopy(strings.toByteArray(), 0, b.array(), 1024, strings.size());
        b.putInt(1560, 1); b.put(1564, (byte) 0x11); b.putShort(1566, (short) 1); b.putLong(1568, 1792); b.putLong(1576, 8);
        return b.array();
    }
    private static final class TestContext extends ContextWrapper {
        final Path root; final String prefix = "driver-test-" + UUID.randomUUID() + "-";
        final Set<String> prefs = new HashSet<>();
        TestContext(Context base, Path root) throws IOException {
            super(base); this.root = root;
            for (String path : new String[]{"files", "cache", "code-cache", "no-backup"}) Files.createDirectories(root.resolve(path));
        }
        @Override public Context getApplicationContext() { return this; }
        @Override public File getFilesDir() { return root.resolve("files").toFile(); }
        @Override public File getCacheDir() { return root.resolve("cache").toFile(); }
        @Override public File getCodeCacheDir() { return root.resolve("code-cache").toFile(); }
        @Override public File getNoBackupFilesDir() { return root.resolve("no-backup").toFile(); }
        @Override public SharedPreferences getSharedPreferences(String name, int mode) {
            prefs.add(prefix + name); return getBaseContext().getSharedPreferences(prefix + name, mode);
        }
        void clear() { for (String name : prefs) getBaseContext().deleteSharedPreferences(name); }
    }
}
