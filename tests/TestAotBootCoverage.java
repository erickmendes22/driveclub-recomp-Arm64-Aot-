// SPDX-License-Identifier: GPL-2.0-or-later
package org.driveclub.port;

import java.io.IOException;
import java.io.RandomAccessFile;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.Arrays;
import java.util.List;

public final class TestAotBootCoverage {
    private static void put(RandomAccessFile f, long n) throws IOException { f.writeLong(Long.reverseBytes(n)); }
    private static long get(RandomAccessFile f) throws IOException { return Long.reverseBytes(f.readLong()); }
    private static void check(boolean ok, String message) { if (!ok) throw new AssertionError(message); }
    private static void fixture(Path boot, boolean adjacent) throws IOException {
        try (RandomAccessFile f = new RandomAccessFile(boot.toFile(), "rw")) {
            f.setLength(0);
            f.writeBytes("BBPROBE6");
            for (long n : new long[]{0x4000,0x10,3,0,0,0,0,0,0,0,0,1}) put(f,n);
            for (long n : new long[]{0x3000,0x1000,0,0,0,0,0,0}) put(f,n);
            byte[] name = new byte[32];
            System.arraycopy("libc.prx".getBytes(java.nio.charset.StandardCharsets.US_ASCII),0,name,0,8);
            f.write(name); put(f,0);
            for (long n : new long[]{0,0x1ab8,5, adjacent ? 0x1ac8 : 0x2000,0x100,6,0x3000,0x100,5}) put(f,n);
            f.write(new byte[0x4000]);
        }
    }
    private static void patches(Path path, long... offsets) throws IOException {
        try (RandomAccessFile f = new RandomAccessFile(path.toFile(), "rw")) {
            f.setLength(0); f.writeBytes("BBPATCH2"); put(f,0x400000); put(f,offsets.length);
            for (long offset : offsets) {
                put(f,offset); put(f,5); f.write(new byte[]{(byte)0xb8,42,0,0,(byte)0xc3});
            }
        }
    }
    public static void main(String[] args) throws Exception {
        if (args.length == 2 && args[0].equals("--fixture")) {
            Path root = Path.of(args[1]);
            List<Long> entries = AotBootImage.write(root.resolve("boot6.bin"),root.resolve("patches.bin"),
                    root.resolve("boot5.bin"),root.resolve("link.json"));
            Path mask = root.resolve("empty-mask.txt");
            Files.writeString(mask,"");
            check(entries.size()==2,"fixture must contain two independent padding entries");
            List<Long> hookEntries = AotEntryCoverage.readHookEntries(root.resolve("hooks.txt"));
            long target = Long.decode(Files.readString(root.resolve("branch-target.txt")));
            check(hookEntries.equals(List.of(target)), "branch needs an explicit executable entry");
            entries.addAll(hookEntries);
            AotEntryCoverage.write(root.resolve("required.txt"),entries,mask);
            return;
        }
        if (args.length == 2 && args[0].equals("--verify")) {
            Path root = Path.of(args[1]);
            AotEntryCoverage.requireUnits(root.resolve("required.txt"),root.resolve("unit-map.txt"));
            return;
        }
        Path root = Files.createTempDirectory("driveclub-aot-coverage");
        try {
            Path boot=root.resolve("boot"), patch=root.resolve("patch"), out=root.resolve("out"), modules=root.resolve("modules");
            fixture(boot,false);
            // Two disjoint writes in original executable padding, reversed order,
            // ordinary text patch, and a non-executable padding patch.
            patches(patch,0x1ae0,0x1ac0,0x10,0x2110);
            byte[] original = Files.readAllBytes(boot);
            List<Long> entries = AotBootImage.write(boot,patch,out,modules);
            check(entries.equals(Arrays.asList(0x1ac0L,0x1ae0L)), "every RX padding record must have its own entry");
            check(Arrays.equals(original,Files.readAllBytes(boot)), "runtime image changed");
            try (RandomAccessFile f = new RandomAccessFile(out.toFile(),"r")) {
                f.seek(8+12*8+7*8+8);
                check(get(f)==0 && get(f)==0x1ae5 && get(f)==5,"RX extent not extended precisely");
                check(get(f)==0x2000 && get(f)==0x115 && get(f)==6,"data padding must remain data");
                check(get(f)==0x3000 && get(f)==0x100 && get(f)==5,"unrelated module changed");
                long image = f.getFilePointer(); f.seek(image+0x1ae0);
                check(f.readUnsignedByte()==0xb8,"padding write absent");
            }
            Path mask=root.resolve("mask"), required=root.resolve("required"), map=root.resolve("map");
            Files.writeString(mask,"0x20\n0x1ac0\n");
            check(AotEntryCoverage.write(required,entries,mask).equals(Arrays.asList("0x20","0x1ac0","0x1ae0")),"merged entries");
            Files.writeString(map,"unit 0x20 0x25 1 0x10 0\nunit 0x1ac0 0x1ac5 0 0x1ac0 0\n");
            try { AotEntryCoverage.requireUnits(required,map); throw new AssertionError("missing epilogue accepted"); }
            catch (IOException expected) { check(expected.getMessage().contains("0x1ae0"),"wrong diagnostic"); }
            Files.writeString(map,"unit 0x20 0x25 1 0x10 0\nunit 0x1ac0 0x1ac5 0 0x1ac0 0\nunit 0x1ae0 0x1ae5 0 0x1ae0 0\n");
            AotEntryCoverage.requireUnits(required,map);
            patches(patch,0x2800,0x2fff);
            try { AotBootImage.write(boot,patch,out,modules); throw new AssertionError("write outside mapped padding accepted"); }
            catch (IOException expected) {}
            fixture(boot,true); patches(patch,0x1ae0);
            try { AotBootImage.write(boot,patch,out,modules); throw new AssertionError("overlap accepted"); }
            catch (IOException expected) {}
            System.out.println("AOT patch coverage regression: passed");
            // Optional private input: run the identical converter on an actual
            // local prepared image, without uploading game content.
            if (args.length == 2) {
                System.out.println("Actual linked image patch entries: " +
                    AotBootImage.write(Path.of(args[0]),Path.of(args[1]),out,modules).stream()
                        .map(n -> String.format("0x%x",n)).toList());
            }
        } finally {
            try (var paths = Files.walk(root)) {
                for (Path p : paths.sorted(java.util.Comparator.reverseOrder()).toList()) Files.deleteIfExists(p);
            }
        }
    }
}
