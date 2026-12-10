// Synthetic SPIR-V only. Execute the generated control-flow graph, including its
// atomic side effects and returned old value, without a game or graphics driver.
#include "../gpu/shadps4/shader_recompiler/backend/spirv/atomic_float_minmax.h"
#include <algorithm>
#include <array>
#include <bit>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <limits>
#include <unordered_map>
#include <vector>

using Sirit::Id;
using u32 = std::uint32_t;

static std::vector<u32> MakeShader(bool minimum, bool legacy = false) {
    Sirit::Module module{0x00010600};
    module.AddCapability(spv::Capability::Shader);
    module.SetMemoryModel(spv::AddressingModel::Logical, spv::MemoryModel::GLSL450);
    const Id uint_type = module.TypeUInt(32), bool_type = module.TypeBool();
    const Id array = module.TypeRuntimeArray(uint_type);
    module.Decorate(array, spv::Decoration::ArrayStride, 4u);
    const Id block = module.TypeStruct(array);
    module.Decorate(block, spv::Decoration::Block);
    module.MemberDecorate(block, 0u, spv::Decoration::Offset, 0u);
    const Id buffer = module.AddGlobalVariable(
        module.TypePointer(spv::StorageClass::StorageBuffer, block), spv::StorageClass::StorageBuffer);
    module.Decorate(buffer, spv::Decoration::DescriptorSet, 0u);
    module.Decorate(buffer, spv::Decoration::Binding, 0u);
    const Id pointer_type = module.TypePointer(spv::StorageClass::StorageBuffer, uint_type);
    const Id zero = module.Constant(uint_type, 0u), one = module.Constant(uint_type, 1u);
    const Id two = module.Constant(uint_type, 2u);
    const Id void_type = module.TypeVoid();
    const Id function = module.OpFunction(void_type, spv::FunctionControlMask::MaskNone,
                                          module.TypeFunction(void_type));
    module.AddEntryPoint(spv::ExecutionModel::GLCompute, function, "main", buffer);
    module.AddExecutionMode(function, spv::ExecutionMode::LocalSize, 1u, 1u, 1u);
    module.AddLabel();
    const Id target = module.OpAccessChain(pointer_type, buffer, zero, zero);
    const Id operand = module.OpLoad(uint_type, module.OpAccessChain(pointer_type, buffer, zero, one));
    Id result{};
    if (legacy) {
        // Reproduce the old eager OpSelect, so the regression proves that its
        // assertions reject the former implementation rather than only a shape.
        const Id sign = module.OpBitwiseAnd(uint_type, operand, module.Constant(uint_type, 0x80000000u));
        const Id negative = module.OpINotEqual(bool_type, sign, zero);
        const Id neg = minimum ? module.OpAtomicUMax(uint_type, target, one, zero, operand)
                               : module.OpAtomicUMin(uint_type, target, one, zero, operand);
        const Id pos = minimum ? module.OpAtomicSMin(uint_type, target, one, zero, operand)
                               : module.OpAtomicSMax(uint_type, target, one, zero, operand);
        result = module.OpSelect(uint_type, negative, neg, pos);
    } else {
        result = Shader::Backend::SPIRV::EmitFloatAtomicMinMaxFallback(
            module, uint_type, bool_type, target, one, zero, operand, minimum);
    }
    module.OpStore(module.OpAccessChain(pointer_type, buffer, zero, two), result);
    module.OpReturn();
    module.OpFunctionEnd();
    return module.Assemble();
}

struct Outcome { u32 stored, returned; unsigned atomics; };

static Outcome Run(const std::vector<u32>& code, u32 initial, u32 operand) {
    std::vector<u32> values(code.at(3), 0);
    std::unordered_map<u32, std::size_t> labels;
    std::size_t first = 0;
    for (std::size_t pc = 5; pc < code.size(); pc += code[pc] >> 16) {
        const u32* w = code.data() + pc;
        assert(w[0] >> 16);
        const auto op = static_cast<spv::Op>(w[0] & 65535);
        if (op == spv::Op::OpConstant) values.at(w[2]) = w[3];
        if (op == spv::Op::OpLabel) {
            labels.emplace(w[1], pc);
            if (!first) first = pc;
        }
    }
    std::array<u32, 3> memory{initial, operand, 0};
    u32 block = 0, predecessor = 0;
    unsigned atomics = 0;
    for (std::size_t pc = first, steps = 0; steps < 100; ++steps) {
        const u32* w = code.data() + pc;
        const u32 count = w[0] >> 16;
        const auto op = static_cast<spv::Op>(w[0] & 65535);
        switch (op) {
        case spv::Op::OpLabel: block = w[1]; break;
        case spv::Op::OpAccessChain: values.at(w[2]) = values.at(w[count - 1]); break;
        case spv::Op::OpLoad: values.at(w[2]) = memory.at(values.at(w[3])); break;
        case spv::Op::OpStore: memory.at(values.at(w[1])) = values.at(w[2]); break;
        case spv::Op::OpBitwiseAnd: values.at(w[2]) = values.at(w[3]) & values.at(w[4]); break;
        case spv::Op::OpINotEqual: values.at(w[2]) = values.at(w[3]) != values.at(w[4]); break;
        case spv::Op::OpSelectionMerge: break;
        case spv::Op::OpBranchConditional:
            predecessor = block;
            pc = labels.at(values.at(w[1]) ? w[2] : w[3]);
            continue;
        case spv::Op::OpBranch:
            predecessor = block;
            pc = labels.at(w[1]);
            continue;
        case spv::Op::OpPhi: {
            bool found = false;
            for (u32 i = 3; i + 1 < count; i += 2) {
                if (w[i + 1] == predecessor) {
                    values.at(w[2]) = values.at(w[i]);
                    found = true;
                }
            }
            assert(found);
            break;
        }
        case spv::Op::OpSelect: values.at(w[2]) = values.at(values.at(w[3]) ? w[4] : w[5]); break;
        case spv::Op::OpAtomicUMin:
        case spv::Op::OpAtomicUMax:
        case spv::Op::OpAtomicSMin:
        case spv::Op::OpAtomicSMax: {
            auto& location = memory.at(values.at(w[3]));
            const auto value = values.at(w[6]);
            values.at(w[2]) = location;
            if (op == spv::Op::OpAtomicUMin) location = std::min(location, value);
            if (op == spv::Op::OpAtomicUMax) location = std::max(location, value);
            if (op == spv::Op::OpAtomicSMin)
                location = std::bit_cast<u32>(std::min(std::bit_cast<std::int32_t>(location), std::bit_cast<std::int32_t>(value)));
            if (op == spv::Op::OpAtomicSMax)
                location = std::bit_cast<u32>(std::max(std::bit_cast<std::int32_t>(location), std::bit_cast<std::int32_t>(value)));
            ++atomics;
            break;
        }
        case spv::Op::OpReturn: return {memory[0], memory[2], atomics};
        default: assert(false && "Unexpected instruction in synthetic atomic shader");
        }
        pc += count;
    }
    assert(false && "Shader did not return");
    return {};
}

int main(int argc, char** argv) {
    const float infinity = std::numeric_limits<float>::infinity();
    const std::array values{-infinity, -1000.0f, -12.5f, -1.0f, -0.0f,
                            0.0f, 0.25f, 1.0f, 12.5f, 1000.0f, infinity};
    unsigned cases = 0, legacy_errors = 0;
    for (const bool minimum : {true, false}) {
        const auto code = MakeShader(minimum), legacy = MakeShader(minimum, true);
        if (argc == 2) {
            std::filesystem::create_directories(argv[1]);
            std::ofstream file(std::filesystem::path(argv[1]) / (minimum ? "min.spv" : "max.spv"), std::ios::binary);
            file.write(reinterpret_cast<const char*>(code.data()), std::streamsize(code.size() * sizeof(u32)));
            assert(file.good());
        }
        for (const float initial : values) for (const float operand : values) {
            const u32 before = std::bit_cast<u32>(initial), arg = std::bit_cast<u32>(operand);
            u32 expected = std::bit_cast<u32>(minimum ? std::min(initial, operand) : std::max(initial, operand));
            if (initial == 0.0f && operand == 0.0f)
                expected = minimum ? (before | arg) : (before & arg);
            const auto actual = Run(code, before, arg), old = Run(legacy, before, arg);
            assert(actual.atomics == 1 && actual.returned == before && actual.stored == expected);
            legacy_errors += old.stored != expected || old.returned != before;
            ++cases;
        }
    }
    assert(legacy_errors > 0);
    std::printf("PASS: %u emitted SPIR-V atomic min/max cases; old eager fallback fails %u\n", cases, legacy_errors);
}
