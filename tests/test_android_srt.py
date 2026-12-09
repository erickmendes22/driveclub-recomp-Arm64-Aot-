# SPDX-License-Identifier: GPL-2.0-or-later
"""Execute the emitted ARM64 code for Driveclub SRT programs."""
import random
import shutil
import struct
import subprocess
import tempfile
import unittest
from pathlib import Path

try:
    import unicorn
    from unicorn import arm64_const as arm
except ImportError:
    unicorn = None

ROOT = Path(__file__).resolve().parents[1]
INCLUDES = ROOT / 'gpu/shadps4'


def build(source, directory, name, extra=()):
    cpp = Path(directory) / (name + '.cpp')
    exe = Path(directory) / name
    cpp.write_text(source)
    subprocess.run(['c++', '-std=c++23', '-O2', '-Wall', '-Wextra', '-Werror',
                    *extra, '-I', str(INCLUDES), str(cpp), '-o', str(exe)], check=True, capture_output=True)
    return exe


@unittest.skipUnless(shutil.which("c++"), "C++ compiler required")
class SrtArm64Tests(unittest.TestCase):
    def test_partial_native_write_is_replayed_and_cache_layout_is_preserved(self):
        cpp = (INCLUDES / "shader_recompiler/ir/passes/flatten_extended_userdata_pass.cpp").read_text()
        start = cpp.index("struct SrtProgramData {")
        end = cpp.index("\n} // namespace Shader", cpp.index("void RunSrtWalker(", start))
        source = r'''
#include <algorithm>
#include <atomic>
#include <cassert>
#include <chrono>
#include <csignal>
#include <csetjmp>
#include <cstdlib>
#include <cstring>
#include <optional>
#include <sys/mman.h>
#include "common/ordered_guest_reads.h"
#include "shader_recompiler/ir/passes/srt_arm64.h"
#define ARCH_ARM64 1
#define __ANDROID__ 1
#define LOG_WARNING(...) ((void)0)
#define LOG_ERROR(...) ((void)0)
#define UNREACHABLE_MSG(...) std::abort()
using u8 = std::uint8_t;
using u32 = std::uint32_t;
using u64 = std::uint64_t;
thread_local sigjmp_buf* runtime_fault_recover = nullptr;
using namespace Shader::Arm64Srt;
namespace Shader {
struct SrtProgramData;
struct SrtWalker { const SrtProgramData* program{}; };
using PFN_SrtWalker = SrtWalker;
struct SrtWalkerStats {
    u64 native_calls, interpreted_calls, checks, fallbacks, native_check_ns, interpreter_check_ns;
};
ACTUAL
}

int calls;
void MockNative(const u32* user, u32* flat) {
    flat[16] = user[4];
    if (++calls > 1) {
        flat[16] = 900;
        std::raise(SIGSEGV);
    }
    flat[17] = user[5];
}

int main() {
    using namespace Shader;
    unsetenv("BB_ANDROID_SRT_NATIVE");
    std::signal(SIGSEGV, [](int) {
        assert(runtime_fault_recover);
        siglongjmp(*runtime_fault_recover, 1);
    });
    u32 user[16]{}, flat[18]{};
    user[4] = 33;
    user[5] = 55;
    SrtProgramData walker;
    walker.words = {SrtMagic, OpCopyImm, 4, 16, OpCopyImm, 5, 17, OpEnd};
    walker.native = MockNative;
    walker.flat_dwords = 18;
    walker.native_enabled = true;
    sigjmp_buf outer;
    runtime_fault_recover = &outer;

    RunSrtWalker(&walker, user, flat);
    assert(calls == 1 && walker.checked && walker.native_enabled);
    user[4] = 77;
    RunSrtWalker(&walker, user, flat);
    assert(calls == 2 && !walker.native_enabled);
    assert(flat[16] == 77 && flat[17] == 55 && runtime_fault_recover == &outer);
    RunSrtWalker(&walker, user, flat);
    assert(calls == 2 && ReadSrtWalkerStats().fallbacks == 1);

    const size_t bytes = walker.words.size() * sizeof(u32);
    const auto loaded = RegisterWalkerCode(static_cast<const u8*>(SrtProgramCode(&walker)), bytes, 18);
    assert(loaded.program && loaded.program->native);
    assert(std::memcmp(SrtProgramCode(loaded.program), walker.words.data(), bytes) == 0);
    const std::vector<u32> static_words{
        SrtMagic, OpPushImm, 0, OpCopyImm, 4, 17, OpCopyImm, 2, 16, OpCopyImm, 5, 18,
        OpPop, OpEnd};
    const auto ranges = StaticGuestRanges(static_words);
    assert(ranges && ranges->size() == 2 && (*ranges)[0].root_offset == 0u &&
           (*ranges)[0].first == 8u && (*ranges)[0].end == 12u &&
           (*ranges)[1].first == 16u && (*ranges)[1].end == 24u);
    const auto leaf = Shader::Arm64Srt::Compile(static_words, 19);
    assert(!leaf.empty());
    assert(std::ranges::none_of(leaf, [](u32 op) {
        return (op & 0xffc003ffu) == 0xd10003ffu; // SUB SP,SP,#imm
    }));
    const std::vector<u32> stacked_words{
        SrtMagic, OpPushImm, 0, OpPushImm, 0, OpCopyImm, 0, 16, OpPop, OpPop, OpEnd};
    const auto stacked = Shader::Arm64Srt::Compile(stacked_words, 17);
    assert(!stacked.empty());
    assert(std::ranges::any_of(stacked, [](u32 op) {
        return (op & 0xffc003ffu) == 0xd10003ffu;
    }));

    // Simulate the decoder retiring queued descriptor writers during a
    // nested walk. Both the pointer load and its resolved destination must
    // see their own writes, in that order, without calling native code.
    u64 pointer = 0;
    u32 descriptor = 0;
    const u64 pointer_address = reinterpret_cast<u64>(&pointer);
    std::memcpy(user, &pointer_address, sizeof(pointer_address));
    SrtProgramData nested;
    nested.words = {SrtMagic, OpPushImm, 0, OpPushImm, 0, OpCopyImm, 0, 16, OpPop, OpPop, OpEnd};
    nested.native = MockNative;
    nested.native_enabled = true;
    nested.guest_ranges = StaticGuestRanges(nested.words);
    assert(!nested.guest_ranges);
    struct Writes { u64* pointer; u32* descriptor; int count = 0; };
    Writes writes{&pointer, &descriptor};
    {
        using Order = Common::OrderedGuestReads;
        const Order order(&writes, [](void* opaque, std::span<const Order::Range> ranges) {
            auto& writes = *static_cast<Writes*>(opaque);
            assert(ranges.size() == 1);
            const auto [address, size] = ranges.front();
            if (++writes.count == 1) {
                assert(address == reinterpret_cast<VAddr>(writes.pointer) && size == 8);
                *writes.pointer = reinterpret_cast<u64>(writes.descriptor);
            } else {
                assert(writes.count == 2 && address == reinterpret_cast<VAddr>(writes.descriptor) &&
                       size == 4);
                *writes.descriptor = 0x70f00;
            }
        });
        RunSrtWalker(&nested, user, flat);
    }
    assert(writes.count == 2 && flat[16] == descriptor && calls == 2);
    assert(!Common::OrderedGuestReads::Active());
}
'''.replace("ACTUAL", cpp[start:end])
        with tempfile.TemporaryDirectory() as directory:
            exe = build(source, directory, "srt-fallback", ("-Wno-clobbered",))
            subprocess.run([str(exe)], check=True)

    @unittest.skipUnless(unicorn, 'Unicorn ARM64 execution engine required')
    def test_native_srt_instructions(self):
        source = r'''
#include <iostream>
#include "shader_recompiler/ir/passes/srt_arm64.h"
int main() {
    std::vector<std::uint32_t> words;
    std::uint32_t value;
    while (std::cin.read(reinterpret_cast<char*>(&value), 4)) words.push_back(value);
    auto out = Shader::Arm64Srt::Compile(words, 8192);
    std::cout.write(reinterpret_cast<const char*>(out.data()), std::streamsize(out.size() * 4));
}
'''
        with tempfile.TemporaryDirectory() as directory:
            exe = build(source, directory, 'srt')

            def run(ops, flat=None, userdata=None, memory=None):
                data = struct.pack('<' + 'I' * (len(ops) + 2), 0x42545253, *ops, 0)
                code = subprocess.run([str(exe)], input=data, capture_output=True, check=True).stdout
                self.assertTrue(code)
                uc = unicorn.Uc(unicorn.UC_ARCH_ARM64, unicorn.UC_MODE_ARM)
                for address in (0x10000, 0x20000, 0x30000, 0x40000): uc.mem_map(address, 0x10000)
                uc.mem_write(0x10000, code)
                uc.mem_write(0x20000, struct.pack('<256I', *(userdata or [0] * 256)))
                initial = flat or [0] * 256
                uc.mem_write(0x30000, struct.pack('<256I', *initial))
                if memory:
                    for address, blob in memory.items(): uc.mem_write(address, blob)
                uc.reg_write(arm.UC_ARM64_REG_X0, 0x20000)
                uc.reg_write(arm.UC_ARM64_REG_X1, 0x30000)
                uc.reg_write(arm.UC_ARM64_REG_SP, 0x4f000)
                uc.reg_write(arm.UC_ARM64_REG_LR, 0x18000)
                for reg in range(19, 30): uc.reg_write(getattr(arm, 'UC_ARM64_REG_X' + str(reg)), reg * 99)
                uc.emu_start(0x10000, 0x18000, count=100000)
                self.assertEqual(uc.reg_read(arm.UC_ARM64_REG_PC), 0x18000)
                self.assertEqual(uc.reg_read(arm.UC_ARM64_REG_SP), 0x4f000)
                for reg in range(19, 30):
                    self.assertEqual(uc.reg_read(getattr(arm, 'UC_ARM64_REG_X' + str(reg))), reg * 99)
                return list(struct.unpack('<256I', bytes(uc.mem_read(0x30000, 1024))))

            # Every arithmetic opcode, including shifts >=32 and unsigned min/max.
            rng = random.Random(713)
            for opcode in range(9, 20):
                if opcode == 17: continue
                for a, b in [(0, 0), (0xffffffff, 32), (0x80000000, 31)] + [
                        (rng.getrandbits(32), rng.getrandbits(32)) for _ in range(5)]:
                    values = {9: a + b, 10: a - b, 11: a * b, 12: a << (b & 31),
                              13: a >> (b & 31), 14: a & b, 15: a | b, 16: a ^ b,
                              18: min(a, b), 19: max(a, b)}
                    # Dynamic copy offset consumes the arithmetic result; compare memory read.
                    expected = values[opcode] & 0xffffffff
                    # A zeroed dynamic copy consumes a value without loading guest memory.
                    self.assertEqual(run([8, a, 8, b, opcode, 0x80000005, 40])[40], 0)
                    # Also use result as a pointer-table index, bounded to mapped data.
                    userdata = list(range(256))
                    ops = [8, a, 8, b, opcode, 8, 255, 14, 5, 41]
                    self.assertEqual(run(ops, userdata=userdata)[41], expected & 255)
            self.assertEqual(run([8, 0xfffffffa, 17, 5, 42], userdata=list(range(256)))[42], 5)
            self.assertEqual(run([8, 0xabcdef01, 8, 8, 8, 12, 20, 8, 255, 14, 5, 43],
                                 userdata=list(range(256)))[43], 0xef)
            # Nested pointers, 48-bit masking, dynamic offsets and both flat-data loads.
            user = [0] * 256
            user[0], user[1] = 0x21000, 0xabcd0000
            memory = {0x21000: struct.pack('<4I', 99, 0x22000, 0, 77),
                      0x22000: struct.pack('<2I', 123, 456)}
            flat = [0] * 256
            flat[2] = 1
            ops = [1, 0, 4, 0, 50, 6, 2, 2, 4, 1, 51, 3, 7, 2, 5, 52, 3]
            result = run(ops, flat=flat, userdata=user, memory=memory)
            self.assertEqual([result[i] for i in (50, 51, 52)], [99, 456, 0x22000])
            # Fault-disabled opcodes avoid accessing an invalid pointer.
            self.assertEqual(run([0x80000001, 0, 0x80000004, 9999, 60, 3])[60], 0)
            # A wide immediate offset uses register addressing, and its dword
            # multiplication still wraps at 32 bits.
            data = [0] * 256
            data[3] = 72
            result = run([4, 0x40000003, 45, 4, 4096, 4096, 7, 4096, 5, 46],
                         userdata=data, memory={0x24000: struct.pack('<I', 3)})
            self.assertEqual([result[45], result[46]], [72, 72])
            for invalid in ([0x42545253, 3, 0], [0x42545253, 8, 1],
                            [0x42545253, 8, 1, 0], [0x42545253, 99, 0],
                            [0x42545253, 4, 1, 8192, 0], [0x42545253, 4, 1, 2, 0],
                            [0x42545253, 7, 16, 5, 17, 0]):
                out = subprocess.run([str(exe)], input=struct.pack('<' + 'I' * len(invalid), *invalid),
                                     capture_output=True, check=True).stdout
                self.assertFalse(out)


if __name__ == "__main__":
    unittest.main()
