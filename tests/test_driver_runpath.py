#!/usr/bin/env python3
"""Exercise the production Java ELF preparer, including the 0.12 import failure.

No test library is loaded. Synthetic AArch64 ELF fixtures cover search-path lists,
build-machine paths, shared dynamic strings, sibling dependencies and corruption.
An optional unmodified real driver ZIP exercises the same production validator.
"""

import argparse
import hashlib
from pathlib import Path
import shutil
import struct
import subprocess
import tempfile
import zipfile
import json

ROOT = Path(__file__).resolve().parents[1]


def u64(data, offset, value):
    struct.pack_into("<Q", data, offset, value)


def elf(paths=(), needed=("dependency.so",), soname="driver.so"):
    data = bytearray(3072)
    data[:7] = b"\x7fELF\x02\x01\x01"
    struct.pack_into("<HHI", data, 16, 3, 183, 1)
    u64(data, 32, 64)
    struct.pack_into("<HHH", data, 52, 64, 56, 2)
    struct.pack_into("<IIQQQQQQ", data, 64, 1, 5, 0, 0, 0, len(data), len(data), 4096)
    strings = bytearray(b"\0HMI\0")

    def add(value):
        value = value.encode() + b"\0"
        existing = strings.find(value)
        if existing >= 0:
            return existing
        index = len(strings)
        strings.extend(value)
        return index

    own = add(soname)
    dependencies = [add(name) for name in needed]
    search = [(tag, add(value)) for tag, value in paths]
    tags = [(5, 1024), (10, len(strings)), (14, own), (6, 2304), (11, 24), (4, 2048)]
    tags += [(1, name) for name in dependencies] + search + [(0, 0)]
    struct.pack_into("<IIQQQQQQ", data, 120, 2, 6, 512, 512, 512, len(tags) * 16, len(tags) * 16, 8)
    changes = []
    for i, (tag, value) in enumerate(tags):
        at = 512 + i * 16
        struct.pack_into("<QQ", data, at, tag, value)
        if tag in (15, 29):
            path = strings[value:strings.find(0, value)].decode()
            if path not in ("", "$ORIGIN", "${ORIGIN}"):
                changes.append(at + 8)
    data[1024:1024 + len(strings)] = strings
    struct.pack_into("<III", data, 2048, 1, 2, 1)
    struct.pack_into("<IBBHQQ", data, 2328, 1, 0x11, 0, 1, 2600, 8)
    # Deliberate payload marker lets byte-for-byte comparison detect accidental
    # writes outside the dynamic string-index fields.
    data[2600:2608] = bytes.fromhex("c0035fd642424242")
    return data, changes


HARNESS = r'''
package org.driveclub.port;
import java.io.*;
import java.lang.reflect.*;
import java.nio.file.*;
import java.util.*;

public final class DriverRunpathHarness {
    static void require(boolean value, String message) {
        if (!value) throw new AssertionError(message);
    }
    static DriverElf.Info prepare(Path path) throws Exception {
        try {
            Method method = DriverElf.class.getDeclaredMethod("prepare", Path.class, boolean.class);
            try { return (DriverElf.Info) method.invoke(null, path, true); }
            catch (InvocationTargetException error) {
                if (error.getCause() instanceof IOException) throw (IOException) error.getCause();
                throw error;
            }
        } catch (NoSuchMethodException oldVersion) {
            // Allows running the same fixtures against the actual 0.12 source.
            return DriverElf.inspect(path, true);
        }
    }
    static int count(DriverElf.Info info) throws Exception {
        try { return DriverElf.Info.class.getDeclaredField("normalizedSearchPaths").getInt(info); }
        catch (NoSuchFieldException oldVersion) { return 0; }
    }
    public static void main(String[] args) throws Exception {
        Path root = Paths.get(args[0]); int passed = 0, failed = 0;
        for (String row : Files.readAllLines(root.resolve("cases.tsv"))) {
            String[] item = row.split("\t", -1);
            Path path = root.resolve(item[0]); byte[] before = Files.readAllBytes(path);
            try {
                boolean reject = item[1].equals("reject");
                DriverElf.Info info;
                try { info = prepare(path); }
                catch (IOException error) {
                    require(reject, "unexpected rejection: " + error.getMessage());
                    require(Arrays.equals(before, Files.readAllBytes(path)), "malformed ELF changed before rejection");
                    passed++; continue;
                }
                require(!reject, "malformed ELF was accepted");
                require(count(info) == Integer.parseInt(item[1]), "wrong normalized entry count");
                require(Arrays.equals(Files.readAllBytes(root.resolve(item[0] + ".expected")), Files.readAllBytes(path)),
                        "changes outside RPATH/RUNPATH d_val, or path not normalized");
                require(String.join(",", info.needed).equals(item[2]), "dependencies changed");
                require(info.soname.equals(item[3]), "SONAME changed");
                DriverElf.Info checked = DriverElf.inspect(path, true);
                require(checked.needed.equals(info.needed) && checked.soname.equals(info.soname), "prepared ELF no longer valid");
                byte[] prepared = Files.readAllBytes(path);
                require(count(prepare(path)) == 0, "preparation is not idempotent");
                require(Arrays.equals(prepared, Files.readAllBytes(path)), "second preparation changed bytes");
                passed++;
            } catch (Throwable error) {
                System.out.println("FAIL " + item[0] + ": " + error); failed++;
            }
        }
        System.out.println("Driver ELF search paths: " + passed + " passed; " + failed + " failed");
        if (failed != 0) System.exit(1);
    }
}
'''


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--source", type=Path, default=ROOT / "android/src/main/java/org/driveclub/port/DriverElf.java")
    parser.add_argument("--driver-zip", type=Path, help="Optional real meta.json driver ZIP; never executed")
    parser.add_argument("--javac", help="Java compiler executable; defaults to javac or the installed jdk.compiler module")
    parser.add_argument("--java", default=shutil.which("java"))
    args = parser.parse_args()
    if not args.java:
        parser.error("Java is required")
    javac = args.javac or shutil.which("javac")
    compiler = [javac] if javac else [args.java, "-m", "jdk.compiler/com.sun.tools.javac.Main"]
    with tempfile.TemporaryDirectory(prefix="driveclub-runpath-") as temporary:
        work = Path(temporary)
        source = work / "DriverElf.java"
        shutil.copyfile(args.source, source)
        (work / "DriverRunpathHarness.java").write_text(HARNESS)
        cases = []

        def case(name, data, changes=(), rejected=False, needed=("dependency.so",), soname="driver.so"):
            expected = bytearray(data)
            for offset in changes:
                u64(expected, offset, 0)
            (work / name).write_bytes(data)
            (work / (name + ".expected")).write_bytes(expected)
            cases.append("\t".join([name, "reject" if rejected else str(len(changes)), ",".join(needed), soname]))

        for i, value in enumerate(("/home/builder/mesa/build", "$ORIGIN:/usr/lib", "${ORIGIN}/../lib",
                                   "/data/data/com.termux/files/usr/lib", "$ORIGIN/../../outside",
                                   ":", "dependency.so", "driver.so", "$ORIGIN/", "${ORIGIN}/.")):
            data, changes = elf(((15, value), (29, value)))
            case(f"paths-{i}.so", data, changes)
        for i, paths in enumerate(((), ((29, ""),), ((29, "$ORIGIN"),), ((15, "${ORIGIN}"),))):
            data, changes = elf(paths)
            case(f"unchanged-{i}.so", data, changes)
        data, changes = elf(((29, "/host/llvm/lib"),), needed=("libc.so",), soname="dependency.so")
        case("sibling.so", data, changes, needed=("libc.so",), soname="dependency.so")
        # All malformed cases reach no write, even if a valid path needing a
        # rewrite precedes the malformed item.
        for kind in ("index", "empty-string", "mapping", "hal", "dependency", "unterminated"):
            data, changes = elf(((15, "/host/build"), (29, "/host/build")),
                                needed=("../outside.so",) if kind == "dependency" else ("dependency.so",))
            if kind == "index":
                u64(data, changes[1], 2**63 - 1)
            elif kind == "empty-string":
                data[1024] = 1
            elif kind == "mapping":
                u64(data, 136, 520)
            elif kind == "hal":
                data[1025:1028] = b"BAD"
            elif kind == "unterminated":
                size = struct.unpack_from("<Q", data, 536)[0]
                data[1024 + size - 1] = 65
            case(f"invalid-{kind}.so", data, rejected=True)

        if args.driver_zip:
            # Validate the genuine archive without changing its contents. The
            # optional real ZIP used by CI is the pinned bundled Turnip package.
            original_zip_hash = hashlib.sha256(args.driver_zip.read_bytes()).hexdigest()
            with zipfile.ZipFile(args.driver_zip) as archive:
                metadata = json.loads(archive.read("meta.json"))
                data = archive.read(metadata["libraryName"])
            # The pinned bundled library exports the HAL and has these needed
            # entries in this order. Keep the exact test pinned as well.
            if hashlib.sha256(data).hexdigest() != "2db3c4601bc3f046596f86d9d189cb5cad693812f8c8c55fe1817ec90ea879ac":
                parser.error("--driver-zip expects the pinned Turnip Gen8 V39-patched archive")
            case("real-turnip.so", data, needed=("libhardware.so", "liblog.so", "libnativewindow.so", "libsync.so",
                                                "libm.so", "libz.so", "libdl.so", "libc.so"), soname="libvulkan_freedreno.so")
        (work / "cases.tsv").write_text("\n".join(cases) + "\n")
        subprocess.run(compiler + ["-d", str(work / "classes"), str(source), str(work / "DriverRunpathHarness.java")], check=True)
        result = subprocess.run([args.java, "-cp", str(work / "classes"), "org.driveclub.port.DriverRunpathHarness", str(work)])
        if args.driver_zip and hashlib.sha256(args.driver_zip.read_bytes()).hexdigest() != original_zip_hash:
            raise AssertionError("Original driver ZIP was modified")
        raise SystemExit(result.returncode)


if __name__ == "__main__":
    main()
