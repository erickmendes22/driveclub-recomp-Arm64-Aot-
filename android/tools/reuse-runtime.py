#!/usr/bin/env python3
"""Reuse only APK native libraries and assets; never copy manifest, DEX or signatures."""
import hashlib
import sys
from pathlib import Path, PurePosixPath
from zipfile import ZipFile

def entries(archive):
    result = {}
    for info in archive.infolist():
        name = info.filename
        if info.is_dir() or not name.startswith(("lib/", "assets/")):
            continue
        if PurePosixPath(name).is_absolute() or ".." in PurePosixPath(name).parts or name in result:
            raise ValueError(f"Invalid APK entry: {name}")
        result[name] = hashlib.sha256(archive.read(info)).hexdigest()
    if not any(k.startswith("lib/arm64-v8a/") for k in result):
        raise ValueError("Missing ARM64 libraries")
    return result

mode, source, destination = sys.argv[1:]
with ZipFile(source) as old:
    hashes = entries(old)
    if mode == "extract":
        for name in hashes:
            path = Path(destination) / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(old.read(name))
        print(f"Extracted {len(hashes)} existing libraries and assets")
    elif mode == "compare":
        with ZipFile(destination) as new:
            actual = entries(new)
        different = sorted(k for k in hashes.keys() | actual.keys() if hashes.get(k) != actual.get(k))
        if different:
            raise SystemExit("Runtime mismatch: " + ", ".join(different))
        print(f"PASS: {len(hashes)} native libraries and assets are byte-identical")
    else:
        raise ValueError(mode)
