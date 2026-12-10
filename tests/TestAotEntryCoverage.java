package org.driveclub.port;

import java.io.IOException;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.charset.StandardCharsets;
import java.util.Locale;
import java.io.BufferedWriter;

public final class TestAotEntryCoverage {
    private static void check(boolean ok, String message) { if (!ok) throw new AssertionError(message); }
    private static void reject(Path required, Path map, long n, String expected) throws Exception {
        try { AotEntryCoverage.requireUnits(required, map, n); throw new AssertionError("accepted invalid map"); }
        catch (IOException bad) { check(bad.getMessage().contains(expected), bad.getMessage()); }
    }
    public static void main(String[] args) throws Exception {
        Path root = Files.createTempDirectory("dc-unit-map");
        try {
            Path required = root.resolve("required"), map = root.resolve("map");
            // Exact failing record from 0.42, plus the actual seven required offsets.
            Files.writeString(required, "0xa8cc33\n0xa8cd2a\n0x1551ac0\n0x1551ae0\n0x2b3ad53\n0x2b3ae86\n0x2b3af68\n");
            String fixture = "unit 0x27d0a 0x27d0a 1 0x27970 0\n" +
                "unit 0xa8cc33 0 1 0xa8cc20 0\nunit 0xa8cd2a 0xa8cd00 1 0xa8cc20 0\n" +
                "unit 0x1551ac0 0x1551add 0 0x1551ac0 0\nunit 0x1551ae0 0x1551aef 0 0x1551ae0 0\n" +
                "unit 0x2b3ad53 0x2b3ad54 1 0x2b3ad50 0\nunit 0x2b3ae86 0x2b3ae86 1 0x2b3ad50 0\n" +
                "unit 0x2b3af68 0x2b3af69 1 0x2b3ad50 0\n";
            Files.writeString(map, fixture);
            AotEntryCoverage.requireUnits(required, map, 8);
            reject(required, map, 9, "biblioteca: 9");
            Files.writeString(map, fixture.replace("unit 0x1551ae0 0x1551aef 0 0x1551ae0 0\n", ""));
            reject(required, map, 7, "0x1551ae0");
            Files.writeString(map, fixture + "unit 0x2b3af68 0x2b3af69 1 0x2b3ad50 0\n");
            reject(required, map, 9, "Mapa AOT invalido");
            Files.writeString(map, fixture.replace("0x27d0a 0x27d0a", "0x27d0a invalid"));
            reject(required, map, 8, "Mapa AOT invalido");
            // Synthetic scale check with the same count as 0.42 (not a game dump).
            try (BufferedWriter output = Files.newBufferedWriter(map, StandardCharsets.US_ASCII)) {
                for (long i = 0; i < 71235; i++) {
                    long start = i * 2;
                    output.write(String.format(Locale.ROOT, "unit 0x%x 0x%x 0 0x%x 0%n", start, start + 1, start));
                }
                output.write(fixture);
            }
            AotEntryCoverage.requireUnits(required, map, 71243);
            System.out.println("PASS: exact 0.42 zero-range record, valid preliminary ranges, 71243 entries, missing/duplicate/truncated/invalid rejection");
        } finally {
            try (var paths = Files.walk(root)) {
                for (Path p : paths.sorted(java.util.Comparator.reverseOrder()).toList()) Files.deleteIfExists(p);
            }
        }
    }
}
