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

    public void testAbsentPatchTargetLeavesOriginalPackIntact() throws Exception {
        byte[] original = "<ViewportQuality><Configuration name=\"default\" /></ViewportQuality>"
                .getBytes(StandardCharsets.UTF_8);
        byte[] candidate = original.clone();
        assertEquals(0, ArchiveQuality.apply(candidate, ArchiveQuality.MIRROR_LOD));
        assertTrue("Absent patch target must preserve all original bytes", Arrays.equals(original, candidate));
    }
}
