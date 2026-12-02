// SPDX-License-Identifier: GPL-2.0-or-later
package org.driveclub.port;

import java.io.BufferedReader;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.List;
import java.util.Locale;
import java.util.TreeSet;

/** Required explicit unit starts, not just the compiler's unsupported-op count. */
final class AotEntryCoverage {
    static List<Long> read(Path path) throws IOException {
        List<Long> entries = new ArrayList<>();
        for (String line : Files.readAllLines(path, StandardCharsets.US_ASCII)) {
            line = line.trim();
            if (line.isEmpty() || line.startsWith("#")) continue;
            if (!line.matches("0x[0-9a-fA-F]+")) throw new IOException("Entrada AOT invalida: " + line);
            try {
                long entry = Long.parseLong(line.substring(2), 16);
                if (entry >= (512L << 20)) throw new NumberFormatException();
                entries.add(entry);
            } catch (NumberFormatException bad) { throw new IOException("Entrada AOT fora dos limites: " + line); }
        }
        return entries;
    }

    static List<String> write(Path output, List<Long> patched, Path masked) throws IOException {
        TreeSet<Long> entries = new TreeSet<>(patched);
        entries.addAll(read(masked));
        List<String> lines = new ArrayList<>();
        for (long entry : entries) lines.add(String.format(Locale.ROOT, "0x%x", entry));
        Files.write(output, lines, StandardCharsets.US_ASCII);
        return lines;
    }

    static void requireUnits(Path required, Path unitMap) throws IOException {
        TreeSet<Long> missing = new TreeSet<>(read(required));
        boolean any = false;
        try (BufferedReader input = Files.newBufferedReader(unitMap, StandardCharsets.US_ASCII)) {
            for (String line; (line = input.readLine()) != null;) {
                if (!line.startsWith("unit ")) continue;
                String[] fields = line.split("\\s+");
                if (fields.length != 6) throw new IOException("Mapa AOT invalido: " + line);
                try {
                    long start = Long.decode(fields[1]), end = Long.decode(fields[2]);
                    if (start < 0 || end <= start) throw new NumberFormatException();
                    missing.remove(start);
                    any = true;
                } catch (NumberFormatException bad) { throw new IOException("Mapa AOT invalido: " + line); }
            }
        }
        if (!any) throw new IOException("Mapa de unidades AOT vazio");
        if (!missing.isEmpty()) {
            List<String> offsets = new ArrayList<>();
            for (long entry : missing) offsets.add(String.format(Locale.ROOT, "0x%x", entry));
            throw new IOException("Entradas AOT obrigatorias sem unidade: " + String.join(", ", offsets));
        }
    }
}
