#!/usr/bin/env python3
"""Generate a tiny, game-independent x86-64 image with two patched code caves."""
import pathlib
import shutil
import struct
import subprocess
import sys

p = pathlib.Path(sys.argv[1]).resolve()
p.mkdir(parents=True, exist_ok=True)
(p / "entry.S").write_text("""
.text
.globl entry
.type entry,@function
entry:
.cfi_startproc
.rept 5
nop
.endr
add $2, %eax
movd %xmm0, %ecx
add %ecx, %eax
movzbl %al, %eax
.rept 5
nop
.endr
ret
.cfi_endproc
.size entry, .-entry
""")
subprocess.run(["as", "--64", str(p / "entry.S"), "-o", str(p / "entry.o")], check=True)
subprocess.run(["ld", "-shared", "-Bsymbolic", "--eh-frame-hdr", "-z", "separate-code",
                "-z", "max-page-size=0x1000", "-e", "entry", str(p / "entry.o"),
                "-o", str(p / "eboot.elf")], check=True)
raw = (p / "eboot.elf").read_bytes()
entry, phoff = struct.unpack_from("<QQ", raw, 24)
phentsize, phnum = struct.unpack_from("<HH", raw, 54)
loads = []
for i in range(phnum):
    kind, flags, off, va, _, filesz, memsz, _ = struct.unpack_from("<II6Q", raw, phoff + i * phentsize)
    if kind == 1:
        loads.append((va, memsz, flags, off, filesz))
size = max(va + memsz for va, memsz, *_ in loads)
flat = bytearray(size)
for va, memsz, flags, off, filesz in loads:
    flat[va:va+filesz] = raw[off:off+filesz]
rx = next(s for s in loads if s[2] & 1)
end = rx[0]+rx[1]
first = (end+15)&~15
second = first+32
assert first > end and second+1 <= (end+4095)&~4095
assert flat[entry:entry+23] == bytes.fromhex("909090909083c002660f7ec101c80fb6c09090909090c3")
module_base = (size+65535)&~65535
image = bytearray(module_base+size)
image[:size] = flat
image[module_base:module_base+size] = flat
segments = [(va, sz, flags) for va, sz, flags, *_ in loads]
segments += [(module_base+va, sz, flags) for va, sz, flags, *_ in loads]
def words(*values):
    return struct.pack("<"+"Q"*len(values), *values)
boot = b"BBPROBE6"+words(len(image),entry,len(segments),0,0,0,0,0,0,0,0,1)
boot += words(module_base,size,module_base+entry,0,0,0,0,0)
boot += b"libc.prx".ljust(32,b"\0")+words(0)
boot += b"".join(words(*s) for s in segments)+image
(p/"boot6.bin").write_bytes(boot)
def jump(source,target):
    return b"\xe9"+struct.pack("<i",target-source-5)
records=[(entry,jump(entry,first)),(entry+17,jump(entry+17,second)),
         (first,b"\xb8"+struct.pack("<I",40)+jump(first+5,entry+5)),(second,b"\xc3"+b"\x90"*7+b"\xb8"+struct.pack("<I",60)+b"\xc3")]
(p/"patches.bin").write_bytes(b"BBPATCH2"+words(0x400000,len(records))+
                            b"".join(words(a,len(b))+b for a,b in records))
(p/"sce_module").mkdir(exist_ok=True)
shutil.copyfile(p/"eboot.elf",p/"sce_module"/"libc.prx")
for a,b in records:
    image[a:a+len(b)] = b
(p/"runtime-image.bin").write_bytes(image)
(p/"entry.txt").write_text(hex(entry))
(p/"branch-target.txt").write_text(hex(second+8))
(p/"hooks.txt").write_text(
    f"# require-entry {second+8:#x}\nhook {entry+5:#x} 3 regs\nhook {entry+14:#x} 3 regs resume={second+8:#x}\n")
print(f"fixture: entry {entry:#x}, padding {first:#x}, {second:#x}, expected 42")

(p / "memory-order.S").write_text("""
.text
.globl transfer
.type transfer,@function
transfer:
.cfi_startproc
mov (%rdi), %rax
mov %rax, (%rsi)
ret
.cfi_endproc
.size transfer, .-transfer
""")
subprocess.run(["as", "--64", str(p / "memory-order.S"),
                "-o", str(p / "memory-order-x86.o")], check=True)
subprocess.run(["ld", "-shared", "-Bsymbolic", "--eh-frame-hdr", "-z", "separate-code",
                "-z", "max-page-size=0x1000", "-e", "transfer", str(p / "memory-order-x86.o"),
                "-o", str(p / "memory-order-x86.elf")], check=True)
with (p / "memory-order-x86.elf").open("rb") as source:
    memory_entry, = struct.unpack_from("<Q", source.read(32), 24)
(p / "memory-order-entry.txt").write_text(hex(memory_entry))
