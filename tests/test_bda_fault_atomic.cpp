// Execute the SPIR-V emitted by the production BDA fault helper with interleaved
// invocations. The previous load/or/store is a negative control for lost pages.
#include "../gpu/shadps4/shader_recompiler/backend/spirv/bda_fault.h"
#include <algorithm>
#include <array>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <vector>

using Sirit::Id;
using u32 = std::uint32_t;

static std::vector<u32> MakeShader(u32 count, bool legacy = false) {
    Sirit::Module module{0x00010600};
    module.AddCapability(spv::Capability::Shader);
    module.SetMemoryModel(spv::AddressingModel::Logical, spv::MemoryModel::GLSL450);
    const Id uint_type = module.TypeUInt(32);
    const Id array = module.TypeRuntimeArray(uint_type);
    module.Decorate(array, spv::Decoration::ArrayStride, 4u);
    const Id block = module.TypeStruct(array);
    module.Decorate(block, spv::Decoration::Block);
    module.MemberDecorate(block, 0u, spv::Decoration::Offset, 0u);
    const Id buffer = module.AddGlobalVariable(
        module.TypePointer(spv::StorageClass::StorageBuffer, block), spv::StorageClass::StorageBuffer);
    module.Decorate(buffer, spv::Decoration::DescriptorSet, 0u);
    module.Decorate(buffer, spv::Decoration::Binding, 0u);
    const Id invocation = module.AddGlobalVariable(
        module.TypePointer(spv::StorageClass::Input, uint_type), spv::StorageClass::Input);
    module.Decorate(invocation, spv::Decoration::BuiltIn, spv::BuiltIn::LocalInvocationIndex);
    const Id pointer_type = module.TypePointer(spv::StorageClass::StorageBuffer, uint_type);
    const Id zero = module.Constant(uint_type, 0u), one = module.Constant(uint_type, 1u);
    const Id void_type = module.TypeVoid();
    const Id function = module.OpFunction(void_type, spv::FunctionControlMask::MaskNone,
                                          module.TypeFunction(void_type));
    module.AddEntryPoint(spv::ExecutionModel::GLCompute, function, "main", buffer, invocation);
    module.AddExecutionMode(function, spv::ExecutionMode::LocalSize, count, 1u, 1u);
    module.AddLabel();
    const Id lane = module.OpLoad(uint_type, invocation);
    const Id word = module.OpShiftRightLogical(uint_type, lane, module.Constant(uint_type, 5u));
    const Id bit = module.OpBitwiseAnd(uint_type, lane, module.Constant(uint_type, 31u));
    const Id mask = module.OpShiftLeftLogical(uint_type, one, bit);
    const Id target = module.OpAccessChain(pointer_type, buffer, zero, word);
    if (legacy) {
        const Id old = module.OpLoad(uint_type, target);
        module.OpStore(target, module.OpBitwiseOr(uint_type, old, mask));
    } else {
        Shader::Backend::SPIRV::EmitBdaPageFault(module, uint_type, target, mask);
    }
    module.OpReturn();
    module.OpFunctionEnd();
    return module.Assemble();
}

static std::array<u32, 2> Run(const std::vector<u32>& code, u32 count, u32 initial,
                              bool reverse) {
    std::vector<u32> constants(code.at(3), 0);
    std::size_t first = 0;
    u32 invocation = 0;
    for (std::size_t pc = 5; pc < code.size(); pc += code[pc] >> 16) {
        const u32* w = code.data() + pc;
        const auto op = static_cast<spv::Op>(w[0] & 65535);
        if (op == spv::Op::OpConstant) constants.at(w[2]) = w[3];
        if (op == spv::Op::OpDecorate && w[2] == u32(spv::Decoration::BuiltIn) &&
            w[3] == u32(spv::BuiltIn::LocalInvocationIndex)) invocation = w[1];
        if (op == spv::Op::OpLabel && !first) first = pc;
    }
    assert(first && invocation);
    std::vector<std::vector<u32>> values(count, constants);
    std::vector<std::size_t> pcs(count, first);
    std::array<u32, 2> memory{initial, initial};
    // One instruction per invocation per round. All ordinary loads can observe
    // the same old word before any store; each atomic still updates that word.
    for (u32 round = 0; round < 100; ++round) {
        u32 finished = 0;
        for (u32 i = 0; i < count; ++i) {
            const u32 lane = reverse ? count - 1 - i : i;
            auto& pc = pcs[lane];
            if (pc == code.size()) { ++finished; continue; }
            auto& v = values[lane];
            const u32* w = code.data() + pc;
            const auto op = static_cast<spv::Op>(w[0] & 65535);
            switch (op) {
            case spv::Op::OpLabel: break;
            case spv::Op::OpLoad:
                v.at(w[2]) = w[3] == invocation ? lane : memory.at(v.at(w[3]));
                break;
            case spv::Op::OpAccessChain: v.at(w[2]) = v.at(w[5]); break;
            case spv::Op::OpShiftRightLogical: v.at(w[2]) = v.at(w[3]) >> v.at(w[4]); break;
            case spv::Op::OpShiftLeftLogical: v.at(w[2]) = v.at(w[3]) << v.at(w[4]); break;
            case spv::Op::OpBitwiseAnd: v.at(w[2]) = v.at(w[3]) & v.at(w[4]); break;
            case spv::Op::OpBitwiseOr: v.at(w[2]) = v.at(w[3]) | v.at(w[4]); break;
            case spv::Op::OpStore: memory.at(v.at(w[1])) = v.at(w[2]); break;
            case spv::Op::OpAtomicOr: {
                auto& target = memory.at(v.at(w[3]));
                v.at(w[2]) = target;
                target |= v.at(w[6]);
                break;
            }
            case spv::Op::OpReturn: pc = code.size(); ++finished; continue;
            default: assert(false && "Unexpected instruction in BDA fault shader");
            }
            pc += w[0] >> 16;
        }
        if (finished == count) return memory;
    }
    assert(false && "BDA fault shader did not return");
    return memory;
}

int main(int argc, char** argv) {
    u32 checked = 0, legacy_errors = 0;
    for (u32 count : {2u, 16u, 32u, 64u}) {
        const auto code = MakeShader(count), legacy = MakeShader(count, true);
        if (argc == 2 && count == 64) {
            std::filesystem::create_directories(argv[1]);
            std::ofstream file(std::filesystem::path(argv[1]) / "bda-fault.spv", std::ios::binary);
            file.write(reinterpret_cast<const char*>(code.data()), std::streamsize(code.size() * sizeof(u32)));
            assert(file.good());
        }
        for (u32 initial : {0u, 0xaaaaaaaau}) for (bool reverse : {false, true}) {
            std::array<u32, 2> expected{initial, initial};
            for (u32 page = 0; page < count; ++page) expected[page / 32] |= 1u << (page % 32);
            assert(Run(code, count, initial, reverse) == expected);
            legacy_errors += Run(legacy, count, initial, reverse) != expected;
            ++checked;
        }
    }
    assert(legacy_errors > 0);
    std::printf("PASS: %u emitted SPIR-V BDA fault cases; old non-atomic marking loses pages in %u\n",
                checked, legacy_errors);
}
