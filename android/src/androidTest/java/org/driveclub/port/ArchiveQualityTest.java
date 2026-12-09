package org.driveclub.port;

import java.nio.charset.StandardCharsets;
import java.util.Arrays;
import android.test.InstrumentationTestCase;

public final class ArchiveQualityTest extends InstrumentationTestCase {
    public void testAppliesEachOptionToItsOwnScopeAndPreservesPackOffsets() throws Exception {
        String original = "start<ViewportQuality>\n" +
                "<!-- padding available for the 1.28 quality edits -->\n" +
                "<Configuration name=\"default\">" +
                "<SolQualityTag name=\"static_objects\"><Settings shadowCullThreshold=\"0.02\" lodBias=\"-2.0\" /></SolQualityTag>" +
                "<ShadowSplit split=\"0\" numLookups=\"32\" /><ShadowSplit split=\"1\" numLookups=\"8\" />" +
                "<Lighting maxShadowCastingSpots=\"8\" /></Configuration>\n" +
                "<Configuration name=\"RearView\" parent=\"default\">" +
                "<SolQualityTag name=\"static_objects\"><Settings lodBias=\"-2.0\" /></SolQualityTag>" +
                "<SolQualityTag name=\"viewed_vehicle\"><Settings lodBias=\"-3.0\" /></SolQualityTag></Configuration>\n" +
                "<Configuration name=\"PhotoMode\"><Lighting maxShadowCastingSpots=\"12\" /></Configuration>" +
                "</ViewportQuality>end";
        for (int mask : new int[]{ArchiveQuality.DISTANT_CASTERS, ArchiveQuality.MIRROR_LOD,
                ArchiveQuality.DISTANT_FILTER, ArchiveQuality.LOCAL_SPOTS, 15}) {
            byte[] pack = original.getBytes(StandardCharsets.UTF_8);
            assertEquals(mask, ArchiveQuality.apply(pack, mask));
            String edited = new String(pack, StandardCharsets.UTF_8);
            assertEquals(original.length(), edited.length());
            assertTrue(edited.startsWith("start<ViewportQuality>"));
            assertTrue(edited.endsWith("</ViewportQuality>end"));
            assertEquals((mask & ArchiveQuality.DISTANT_CASTERS) == 0,
                    edited.contains("shadowCullThreshold=\"0.02\""));
            assertEquals((mask & ArchiveQuality.MIRROR_LOD) != 0, edited.contains("lodBias=\"-1.5\""));
            assertEquals((mask & ArchiveQuality.DISTANT_FILTER) != 0, edited.contains("numLookups=\"4\""));
            assertEquals((mask & ArchiveQuality.LOCAL_SPOTS) != 0, edited.contains("maxShadowCastingSpots=\"6\""));
            assertTrue(edited.contains("numLookups=\"32\""));
            assertTrue(edited.contains("lodBias=\"-3.0\""));
            assertTrue(edited.contains("maxShadowCastingSpots=\"12\""));
        }
    }

    public void testDistantFilterCanOverrideImplicitDefaultOnExistingSplit() throws Exception {
        String source = "<ViewportQuality><!-- reserved room for an attribute -->"
                + "<Configuration name='default'><ShadowSplit split='0' numLookups='32'/>"
                + "<ShadowSplit split='1'/><ShadowSplit split='2' numLookups='8.0'/></Configuration>"
                + "</ViewportQuality>";
        byte[] pack = source.getBytes(StandardCharsets.UTF_8);
        assertEquals(ArchiveQuality.DISTANT_FILTER, ArchiveQuality.apply(pack, ArchiveQuality.DISTANT_FILTER));
        String edited = new String(pack, StandardCharsets.UTF_8);
        assertTrue(edited.contains("split='0' numLookups='32'"));
        assertTrue(edited.contains("split='1' numLookups=\"4\""));
        assertTrue(edited.contains("split='2' numLookups='4'"));
        assertEquals(source.length(), edited.length());
    }

    public void testDatxCompressedNameAndHashMustAgree() throws Exception {
        byte[] compressed = new byte[]{(byte)128, (byte)129, 'a', 'l', '.', 'r', 'p', 'k', 0};
        java.nio.ByteBuffer ndx = java.nio.ByteBuffer.allocate(0x45 + 256 + compressed.length + 32).order(java.nio.ByteOrder.LITTLE_ENDIAN);
        ndx.putInt(0x58544144).putInt(4300).putLong(Long.MAX_VALUE);
        ndx.putInt(0x18,13); ndx.putInt(0x1c,1); ndx.putInt(0x24,65536); ndx.putInt(0x38,1);
        ndx.put(0x3c,(byte)128);
        ndx.put(0x3d,(byte)'g'); ndx.put(0x3e,(byte)'o');
        ndx.put(0x3d+128,(byte)'l'); ndx.put(0x3e+128,(byte)'b');
        ndx.position(0x3d+256);
        ndx.putInt(compressed.length).put(compressed).putInt(0x12345678);
        ndx.putLong((280858L<<16)|966).putInt(21082459).putInt(0x78bfea9d).put(new byte[16]);
        DatxQualityIndex.Entry entry = DatxQualityIndex.read(ndx);
        assertEquals("game966.dat",entry.volumeName());
        assertEquals(280858L,entry.offset);
        assertEquals(21082459,entry.size);
        ndx.put(0x3d,(byte)'x');
        try {
            DatxQualityIndex.read(ndx);
            fail("A different decoded name must not be trusted solely by hash");
        } catch (java.io.IOException expected) {
            assertTrue(expected.getMessage().contains("nome"));
        }
    }

    public void testArchiveOverlayIsVisibleThroughEveryRuntimeFileEntryPoint() throws Exception {
        android.content.Context context = getInstrumentation().getTargetContext();
        java.nio.file.Path root = context.getNoBackupFilesDir().toPath()
                .resolve("driveclub/installed/quality-test-" + java.util.UUID.randomUUID());
        java.nio.file.Files.createDirectories(root);
        byte[] original = rpk("<ViewportQuality><!-- reserve sufficient bytes for edits -->" +
                "<Configuration name=\"default\"><Lighting maxShadowCastingSpots=\"8\"/>" +
                "</Configuration></ViewportQuality>", "other.xml");
        java.nio.file.Path pack = root.resolve("global.rpk");
        try {
            // Use the real archive entry layout, not a loose XML file. The game
            // must see a new loose overlay while the original DATX data stays intact.
            int chunk = 512, offset = 200;
            byte[] plain = new byte[chunk * 2];
            System.arraycopy(original, 0, plain, offset, original.length);
            byte[] names = "global.rpk\0".getBytes(StandardCharsets.US_ASCII);
            java.nio.ByteBuffer ndx = java.nio.ByteBuffer.allocate(0x45 + names.length + 32).order(java.nio.ByteOrder.LITTLE_ENDIAN);
            ndx.putInt(0x58544144).putInt(4300).putLong(Long.MAX_VALUE);
            ndx.putInt(0x18, 13); ndx.putInt(0x1c, 1); ndx.putInt(0x24, chunk); ndx.putInt(0x38, 1);
            ndx.position(0x3c);
            ndx.put((byte)0).putInt(names.length).put(names).putInt(0x12345678);
            ndx.putLong(((long)offset << 16) | 7).putInt(original.length).putInt(0x78bfea9d);
            ndx.put(java.security.MessageDigest.getInstance("MD5").digest(original));
            DatxQualityIndex.Entry record = DatxQualityIndex.read(ndx);
            assertEquals(7, record.volume);
            assertEquals((long)offset, record.offset);
            record.verify(original);
            byte[] corrupt = original.clone();
            corrupt[0] ^= 1;
            try {
                record.verify(corrupt);
                fail("Corrupted DATX content must not become an overlay");
            } catch (java.io.IOException expected) {
                assertTrue(expected.getMessage().contains("MD5"));
            }
            java.nio.ByteBuffer dat = java.nio.ByteBuffer.allocate(0x30 + plain.length)
                    .order(java.nio.ByteOrder.LITTLE_ENDIAN);
            dat.put("DATF".getBytes(StandardCharsets.US_ASCII));
            dat.putInt(0x18, 2); dat.putInt(0x1c, chunk);
            dat.position(0x20); dat.put("CHNK".getBytes(StandardCharsets.US_ASCII));
            dat.putInt(chunk); dat.putInt(chunk); dat.put("DATA".getBytes(StandardCharsets.US_ASCII));
            dat.put(plain);
            java.nio.file.Files.write(root.resolve("game.ndx"), ndx.array());
            java.nio.file.Files.write(root.resolve("game007.dat"), dat.array());
            android.net.Uri uri = android.net.Uri.fromFile(root.toFile());
            try (RuntimeFiles files = new RuntimeFiles(context, uri, uri)) {
                assertFalse(files.hasFile("global.rpk"));
                assertEquals(ArchiveQuality.LOCAL_SPOTS, files.configureArchiveQuality(ArchiveQuality.LOCAL_SPOTS));
                assertTrue(files.hasFile("GLOBAL.RPK"));
                assertTrue(Arrays.asList(files.listFiles("")).contains("f:global.rpk"));
                assertEquals(original.length, files.statFile("global.rpk")[0]);
                byte[] actual = new byte[original.length];
                try (android.os.ParcelFileDescriptor descriptor =
                             android.os.ParcelFileDescriptor.adoptFd(files.openFile("global.rpk"));
                     java.io.DataInputStream stream = new java.io.DataInputStream(
                             new android.os.ParcelFileDescriptor.AutoCloseInputStream(descriptor))) {
                    stream.readFully(actual);
                }
                assertTrue(new String(actual, StandardCharsets.UTF_8).contains("maxShadowCastingSpots=\"6\""));
                assertNotNull(files.resolveFile("global.rpk"));
                // Reconfiguration must not read an already-patched overlay or leave stale descriptors.
                assertEquals(0, files.configureArchiveQuality(0));
                assertFalse(files.hasFile("global.rpk"));
                assertFalse(Arrays.asList(files.listFiles("")).contains("f:global.rpk"));
                assertNull(files.resolveFile("global.rpk"));
            }
            assertFalse(java.nio.file.Files.exists(pack));
            assertTrue(Arrays.equals(dat.array(), java.nio.file.Files.readAllBytes(root.resolve("game007.dat"))));
        } finally {
            java.nio.file.Files.deleteIfExists(root.resolve("game.ndx"));
            java.nio.file.Files.deleteIfExists(root.resolve("game007.dat"));
            java.nio.file.Files.deleteIfExists(root);
        }
    }

    public void testEmbeddedLegacyBytesAndInheritedMirrorDoNotRequireDom() throws Exception {
        String original = "BIN\u00ff<ViewportQuality>\r\n" +
                "<!-- legacy -- comment \u00ff and reserved space for inherited mirror settings .................................................... -->\r\n" +
                "<Configuration name='default'><SolQualityTag name='static_objects'><Settings shadowCullThreshold='0.02' lodBias='-2.0'/></SolQualityTag>" +
                "<SolQualityTag name='ground'><Settings lodBias='-1.0'/></SolQualityTag>" +
                "<ShadowSplit split='0' numLookups='32'/><ShadowSplit split='1' numLookups='8'/><Lighting maxShadowCastingSpots='8'/></Configuration>" +
                "<Configuration name='RearView' parent='default'><SolQualityTag name='static_objects'><Settings lodBias='-2.0'/></SolQualityTag></Configuration>" +
                "</ViewportQuality>END\u00fe";
        byte[] bytes = original.getBytes(StandardCharsets.ISO_8859_1);
        assertEquals(15, ArchiveQuality.apply(bytes, 15));
        String changed = new String(bytes, StandardCharsets.ISO_8859_1);
        assertEquals(original.length(), changed.length());
        assertTrue(changed.startsWith("BIN\u00ff<ViewportQuality>"));
        assertTrue(changed.endsWith("</ViewportQuality>END\u00fe"));
        assertTrue(changed.contains("shadowCullThreshold='0.025'"));
        assertTrue(changed.contains("lodBias='-1.5'"));
        assertTrue(changed.contains("lodBias=\"-0.5\""));
        assertTrue(changed.contains("numLookups='4'"));
        assertTrue(changed.contains("maxShadowCastingSpots='6'"));
        assertTrue(changed.contains("numLookups='32'"));
    }

    private static byte[] latin(String value) { return value.getBytes(StandardCharsets.ISO_8859_1); }

    /** PS4 resource header, two XML entries and a ResourceInfo table. */
    private static byte[] rpk(String xml, String secondName) {
        byte[] target = latin(xml);
        byte[] decoy = latin("<ViewportQuality><Configuration name='default'><Lighting maxShadowCastingSpots='99'/></Configuration></ViewportQuality>");
        byte[] names = latin("data/viewportquality.xml\0" + secondName + "\0");
        long first = (39L << 48) | 7, second = (39L << 48) | 9;
        java.nio.ByteBuffer b = java.nio.ByteBuffer.allocate(4096).order(java.nio.ByteOrder.LITTLE_ENDIAN);
        b.put(latin("EVOSLITL")).putInt(18).put(latin("Resource PacK file"));
        int tocSizeAt = b.position(); b.putInt(0).putInt(0);
        int off1 = b.position(); b.put(latin("EVOSLITL")).putLong(second).putInt(1).putInt(decoy.length).put(decoy);
        int off2 = b.position(); b.put(latin("EVOSLITL")).putLong(first).putInt(1).putInt(target.length).put(target);
        int toc = b.position();
        b.put(latin("EVOSLITL")).putLong(1L << 48).putInt(0x40002).putInt(0x11111111);
        b.putInt(2).putInt(0).putInt(0).putInt(names.length).putInt(0).putInt(0).putInt(0).putLong(first).put(names);
        b.putLong(first).putInt(target.length+24).putInt(off2).putShort((short)0).putShort((short)1).putInt(0).putShort((short)0);
        b.putLong(second).putInt(decoy.length+24).putInt(off1).putShort((short)0).putShort((short)1).putInt(latin("data/viewportquality.xml\0").length).putShort((short)0);
        b.putInt(tocSizeAt, b.position()-toc); b.putInt(tocSizeAt+4,toc);
        return Arrays.copyOf(b.array(), b.position());
    }

    public void testResourceTableSelectsXmlAndPreservesDecoyAndOffsets() throws Exception {
        String xml = "<ViewportQuality><!-- </ViewportQuality> example and space -->" +
                "<Configuration name='default'><Lighting maxShadowCastingSpots='8'/></Configuration><Unrelated> </ViewportQuality>";
        byte[] pack = rpk(xml, "other.xml"), original = pack.clone();
        java.util.ArrayList<String> diagnostic = new java.util.ArrayList<>();
        assertEquals(8, RpkViewportResource.apply(pack, 8, diagnostic::add));
        String changed = new String(pack, StandardCharsets.ISO_8859_1);
        assertTrue(changed.contains("maxShadowCastingSpots='6'"));
        assertTrue(changed.contains("maxShadowCastingSpots='99'"));
        int differences = 0;
        for (int i = 0; i < pack.length; i++) if (pack[i] != original[i]) differences++;
        assertEquals(1, differences);
        pack = rpk(xml, "viewportquality.xml"); original = pack.clone();
        try {
            RpkViewportResource.apply(pack, 8, diagnostic::add);
            fail("Ambiguous indexed resources must not be modified");
        } catch (java.io.IOException expected) { assertTrue(Arrays.equals(pack, original)); }
        pack = rpk(xml, "other.xml"); pack[0] = 0; original = pack.clone();
        try {
            RpkViewportResource.apply(pack, 8, diagnostic::add);
            fail("Invalid resource pack must not be modified");
        } catch (java.io.IOException expected) { assertTrue(Arrays.equals(pack, original)); }
    }

    public void testIndexedXmlPreservesPrologAndTailAndHonorsItsRecordSize() throws Exception {
        String prolog = "\u00ef\u00bb\u00bf<?xml version='1.0'?>\r\n" +
                "<!-- <ViewportQuality> is documentation -->";
        String document = prolog + "<ViewportQuality version='1'>" +
                "<Configuration name='default'><Lighting maxShadowCastingSpots='8'/></Configuration>" +
                "</ViewportQuality >\0\u00ff";
        byte[] pack = rpk(document, "other.xml");
        int length = pack.length;
        assertEquals(ArchiveQuality.LOCAL_SPOTS,
                RpkViewportResource.apply(pack, ArchiveQuality.LOCAL_SPOTS, ignored -> {}));
        String changed = new String(pack, StandardCharsets.ISO_8859_1);
        assertTrue(changed.contains(prolog + "<ViewportQuality version='1'>"));
        assertTrue(changed.contains("maxShadowCastingSpots='6'"));
        assertTrue(changed.contains("</ViewportQuality >\0\u00ff"));
        assertEquals(length, pack.length);

        pack = rpk(document, "other.xml");
        java.nio.ByteBuffer index = java.nio.ByteBuffer.wrap(pack)
                .order(java.nio.ByteOrder.LITTLE_ENDIAN);
        int toc = index.getInt(34);
        int namesSize = index.getInt(toc + 36);
        int firstEntry = toc + 60 + namesSize;
        index.putInt(firstEntry + 8, latin(document).length + 23);
        byte[] before = pack.clone();
        try {
            RpkViewportResource.apply(pack, ArchiveQuality.LOCAL_SPOTS, ignored -> {});
            fail("The indexed span must cover the full XML header and contents");
        } catch (java.io.IOException expected) {
            assertTrue(Arrays.equals(pack, before));
        }
    }

    public void testAbsentPatchTargetLeavesOriginalPackIntact() throws Exception {
        byte[] original = "<ViewportQuality><Configuration name=\"default\" /></ViewportQuality>"
                .getBytes(StandardCharsets.UTF_8);
        byte[] candidate = original.clone();
        assertEquals(0, ArchiveQuality.apply(candidate, ArchiveQuality.MIRROR_LOD));
        assertTrue("Absent patch target must preserve all original bytes", Arrays.equals(original, candidate));
    }
}
