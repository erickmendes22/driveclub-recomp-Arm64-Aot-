// Synthetic IR only. Run the production LDS pass, then execute its result with
// adversarial invocation scheduling. Missing barriers expose stale shared data;
// a barrier reached by only part of the workgroup is rejected as divergent.
#include <algorithm>
#include <array>
#include <bit>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <unordered_map>
#include <vector>
#include "shader_recompiler/ir/ir_emitter.h"
#include "shader_recompiler/ir/program.h"
#include "shader_recompiler/profile.h"

namespace Shader::Optimization {
void SharedMemoryBarrierPass(IR::Program&, const RuntimeInfo&, const Profile&);
}

// The pass and IR implementation are production code. Only their logging/assert
// platform sink is supplied here, so this test does not need a Vulkan device.
namespace Common::Log {
bool ShouldLog(std::string_view, Level) { return false; }
void Write(std::string_view, Level, const char*, int, const char*, std::string&&) {}
}
void assert_fail_impl() { std::abort(); }
[[noreturn]] void unreachable_impl() { std::abort(); }

namespace IR = Shader::IR;
using Node = IR::AbstractSyntaxNode;

struct Kernel {
    Common::ObjectPool<IR::Inst> pool;
    Shader::Info info{};
    IR::Program program{info};
    std::vector<std::unique_ptr<IR::Block>> blocks;
    Shader::RuntimeInfo runtime{};
    Shader::Profile profile{};

    explicit Kernel(std::array<u32, 3> dimensions, u32 subgroup = 64) {
        info.hw_stage = Shader::HwStage::Compute;
        runtime.hw.cs.workgroup_size = dimensions;
        runtime.hw.cs.shared_memory_size = Count() * 4;
        profile.subgroup_size = subgroup;
        profile.needs_lds_barriers = true;
        profile.lds_barriers_multi_wave = true;
    }
    u32 Count() const {
        const auto& d = runtime.hw.cs.workgroup_size;
        return d[0] * d[1] * d[2];
    }
    IR::Block& NewBlock() {
        auto& block = *blocks.emplace_back(std::make_unique<IR::Block>(pool));
        program.blocks.push_back(&block);
        return block;
    }
    void Add(IR::Block& block) {
        program.syntax_list.push_back({.data{.block = &block}, .type = Node::Type::Block});
    }
    void Apply(bool enabled = true) {
        profile.needs_lds_barriers = enabled;
        Shader::Optimization::SharedMemoryBarrierPass(program, runtime, profile);
    }
};

static IR::U32 Index(IR::IREmitter& ir, const Kernel& kernel) {
    const auto& d = kernel.runtime.hw.cs.workgroup_size;
    const auto x = ir.GetAttributeU32(IR::Attribute::LocalInvocationId, 0);
    const auto y = ir.GetAttributeU32(IR::Attribute::LocalInvocationId, 1);
    const auto z = ir.GetAttributeU32(IR::Attribute::LocalInvocationId, 2);
    return IR::U32{ir.IAdd(x, ir.IAdd(ir.IMul(y, ir.Imm32(d[0])),
                                    ir.IMul(z, ir.Imm32(d[0] * d[1]))))};
}

static void Exchange(IR::IREmitter& ir, const IR::U32& index) {
    const auto own = IR::U32{ir.IMul(index, ir.Imm32(4u))};
    const auto next = IR::U32{ir.IMul(ir.BitwiseXor(index, ir.Imm32(1u)), ir.Imm32(4u))};
    const auto output = IR::U32{ir.IMul(index, ir.Imm32(8u))};
    ir.WriteShared(32, ir.IAdd(index, ir.Imm32(11u)), own);
    const auto first = ir.LoadShared(32, false, next);
    ir.StoreBufferU32(1, ir.Imm32(0u), output, first, {});
    // A second round also checks the read->write dependency: every invocation
    // must finish reading the old round before another one overwrites it.
    ir.WriteShared(32, ir.IAdd(index, ir.Imm32(111u)), own);
    const auto second = ir.LoadShared(32, false, next);
    ir.StoreBufferU32(1, ir.Imm32(0u), ir.IAdd(output, ir.Imm32(4u)), second, {});
    ir.Epilogue();
}

enum class Condition { LocalId, LocalIndex, GlobalId, Lane, Atomic, Broadcast, BroadcastLocal,
                       Ballot, Mixed, SplitBroadcast };

static void BuildConditional(Kernel& kernel, Condition source) {
    auto& entry = kernel.NewBlock();
    auto& body = kernel.NewBlock();
    auto& merge = kernel.NewBlock();
    IR::IREmitter ir(entry);
    const auto index = Index(ir, kernel);
    IR::U32 varying;
    switch (source) {
    case Condition::LocalId:
    case Condition::BroadcastLocal: varying = ir.GetAttributeU32(IR::Attribute::LocalInvocationId); break;
    case Condition::LocalIndex: varying = ir.GetAttributeU32(IR::Attribute::LocalInvocationIndex); break;
    case Condition::GlobalId: varying = ir.GetAttributeU32(IR::Attribute::GlobalInvocationId); break;
    case Condition::Atomic:
        kernel.runtime.hw.cs.shared_memory_size += 4;
        varying = IR::U32{ir.SharedAtomicIAdd(ir.Imm32(kernel.Count() * 4), ir.Imm32(1u), false)};
        break;
    default: varying = ir.LaneId(); break;
    }
    auto cond = ir.IEqual(ir.BitwiseAnd(varying, ir.Imm32(1u)), ir.Imm32(0u));
    const bool uniform = source == Condition::Broadcast || source == Condition::BroadcastLocal ||
                         source == Condition::Ballot;
    if (uniform || source == Condition::Mixed) {
        const auto leader = source == Condition::Ballot
                                ? ir.BallotFindLsb(ir.Ballot(ir.Imm1(true)))
                                : ir.ReadFirstLane(varying);
        const auto leader_zero = ir.IEqual(leader, ir.Imm32(0u));
        cond = source == Condition::Mixed ? ir.LogicalAnd(cond, leader_zero) : leader_zero;
    } else if (source == Condition::SplitBroadcast) {
        cond = ir.ILessThan(ir.ReadFirstLane(index), ir.Imm32(kernel.profile.subgroup_size), false);
    } else if (source == Condition::Atomic) {
        cond = ir.IEqual(varying, ir.Imm32(kernel.Count() - 1));
    }
    ir.Epilogue();
    IR::IREmitter inside(body);
    IR::IREmitter after(merge);
    if (uniform) {
        Exchange(inside, index);
    } else if (source == Condition::Atomic) {
        inside.WriteShared(32, inside.Imm32(999u), inside.Imm32(0u));
        inside.Epilogue();
        const auto value = after.LoadShared(32, false, after.Imm32(0u));
        after.StoreBufferU32(1, after.Imm32(0u), after.IMul(index, after.Imm32(8u)), value, {});
    } else {
        inside.WriteShared(32, inside.IAdd(index, inside.Imm32(11u)),
                           IR::U32{inside.IMul(index, inside.Imm32(4u))});
        inside.Epilogue();
        const auto owner = source == Condition::SplitBroadcast
                               ? after.BitwiseAnd(index, after.Imm32(kernel.profile.subgroup_size - 1))
                               : after.BitwiseAnd(index, after.Imm32(~1u));
        const auto value = after.LoadShared(32, false, IR::U32{after.IMul(owner, after.Imm32(4u))});
        after.StoreBufferU32(1, after.Imm32(0u), after.IMul(index, after.Imm32(8u)), value, {});
    }
    after.Epilogue();
    kernel.Add(entry);
    kernel.program.syntax_list.push_back({.data{.if_node{cond, &body, &merge}}, .type = Node::Type::If});
    kernel.Add(body);
    kernel.program.syntax_list.push_back({.data{.end_if{&merge}}, .type = Node::Type::EndIf});
    kernel.Add(merge);
}

static void BuildPhiConditional(Kernel& kernel, bool uniform) {
    auto& entry = kernel.NewBlock();
    auto& selected = kernel.NewBlock();
    auto& join = kernel.NewBlock();
    auto& body = kernel.NewBlock();
    auto& merge = kernel.NewBlock();
    IR::IREmitter before(entry);
    const auto index = Index(before, kernel);
    const auto lane = before.LaneId();
    const auto selector = uniform
        ? before.IEqual(before.ReadFirstLane(lane), before.Imm32(0u))
        : before.IEqual(before.BitwiseAnd(lane, before.Imm32(1u)), before.Imm32(0u));
    auto& phi = *join.PrependNewInst(join.begin(), IR::Opcode::Phi);
    phi.SetFlags(IR::Type::U32);
    phi.AddPhiOperand(&entry, before.Imm32(1u));
    phi.AddPhiOperand(&selected, before.Imm32(0u));
    IR::IREmitter condition(join);
    const auto take_body = condition.IEqual(IR::U32{IR::Value{&phi}}, condition.Imm32(0u));
    IR::IREmitter inside(body), after(merge);
    if (uniform) {
        Exchange(inside, index);
    } else {
        inside.WriteShared(32, inside.IAdd(index, inside.Imm32(11u)),
                           IR::U32{inside.IMul(index, inside.Imm32(4u))});
        const auto owner = after.BitwiseAnd(index, after.Imm32(~1u));
        const auto value = after.LoadShared(32, false, IR::U32{after.IMul(owner, after.Imm32(4u))});
        after.StoreBufferU32(1, after.Imm32(0u), after.IMul(index, after.Imm32(8u)), value, {});
    }
    entry.AddBranch(&selected); entry.AddBranch(&join); selected.AddBranch(&join);
    join.AddBranch(&body); join.AddBranch(&merge); body.AddBranch(&merge);
    kernel.Add(entry);
    kernel.program.syntax_list.push_back({.data{.if_node{selector, &selected, &join}}, .type = Node::Type::If});
    kernel.Add(selected);
    kernel.program.syntax_list.push_back({.data{.end_if{&join}}, .type = Node::Type::EndIf});
    kernel.Add(join);
    kernel.program.syntax_list.push_back({.data{.if_node{take_body, &body, &merge}}, .type = Node::Type::If});
    kernel.Add(body);
    kernel.program.syntax_list.push_back({.data{.end_if{&merge}}, .type = Node::Type::EndIf});
    kernel.Add(merge);
}

static void BuildEarlyReturn(Kernel& kernel, bool uniform) {
    auto& entry = kernel.NewBlock();
    auto& body = kernel.NewBlock();
    auto& returning = kernel.NewBlock();
    auto& inner_merge = kernel.NewBlock();
    auto& merge = kernel.NewBlock();
    IR::IREmitter before(entry);
    const auto index = Index(before, kernel);
    const auto lane = before.LaneId();
    // The uniform branch is false for every invocation: it must not disable
    // the barriers needed by the exchange that the whole workgroup executes.
    const auto selector = uniform
        ? before.IEqual(before.ReadFirstLane(lane), before.Imm32(1u))
        : before.IEqual(before.BitwiseAnd(lane, before.Imm32(1u)), before.Imm32(0u));
    IR::IREmitter nested(body);
    const auto always = nested.IEqual(nested.ReadFirstLane(lane), nested.Imm32(0u));
    IR::IREmitter(returning).Epilogue();
    IR::IREmitter after(merge);
    if (uniform) {
        Exchange(after, index);
    } else {
        // Remaining invocations only use their own LDS slot. No one waits for
        // data from a returned invocation, so this needs no control barrier.
        const auto own = IR::U32{after.IMul(index, after.Imm32(4u))};
        after.WriteShared(32, after.IAdd(index, after.Imm32(11u)), own);
        const auto value = after.LoadShared(32, false, own);
        after.StoreBufferU32(1, after.Imm32(0u), after.IMul(index, after.Imm32(8u)), value, {});
    }
    kernel.Add(entry);
    kernel.program.syntax_list.push_back({.data{.if_node{selector, &body, &merge}}, .type = Node::Type::If});
    kernel.Add(body);
    // A uniform inner condition must not hide the divergent outer scope.
    kernel.program.syntax_list.push_back({.data{.if_node{always, &returning, &inner_merge}}, .type = Node::Type::If});
    kernel.Add(returning);
    kernel.program.syntax_list.push_back({.type = Node::Type::Return});
    kernel.program.syntax_list.push_back({.data{.end_if{&inner_merge}}, .type = Node::Type::EndIf});
    kernel.Add(inner_merge);
    kernel.program.syntax_list.push_back({.data{.end_if{&merge}}, .type = Node::Type::EndIf});
    kernel.Add(merge);
}

struct Step {
    const IR::Inst* instruction{};
    const IR::Block* block{};
    IR::U1 condition{};
    size_t skip{};
    bool returns{};
};
struct Result { std::vector<u32> output; bool divergent_barrier{}; };

static Result Run(const Kernel& kernel) {
    std::vector<Step> code;
    std::vector<size_t> branches;
    for (const auto& node : kernel.program.syntax_list) {
        if (node.type == Node::Type::Block) {
            code.push_back({.block = node.data.block});
            for (const auto& inst : node.data.block->Instructions()) code.push_back({.instruction = &inst});
        } else if (node.type == Node::Type::If) {
            branches.push_back(code.size());
            code.push_back({.condition = node.data.if_node.cond});
        } else if (node.type == Node::Type::EndIf) {
            code.at(branches.back()).skip = code.size(); branches.pop_back();
        } else if (node.type == Node::Type::Return) {
            code.push_back({.returns = true});
        } else { std::abort(); }
    }
    const u32 count = kernel.Count();
    Result result{std::vector<u32>(count * 2, 0)};
    std::vector<u32> shared(kernel.runtime.hw.cs.shared_memory_size / 4, 0), pc(count, 0);
    std::vector<const IR::Inst*> stopped(count, nullptr);
    std::vector<const IR::Block*> current(count, nullptr), predecessor(count, nullptr);
    std::vector<std::unordered_map<const IR::Inst*, u64>> values(count);
    const auto pure = [&](auto&& self, const IR::Value& value, u32 lane) -> u64 {
        if (value.IsImmediate()) {
            switch (value.Type()) {
            case IR::Type::U1: return value.U1();
            case IR::Type::U32: return value.U32();
            case IR::Type::U64: return value.U64();
            default: std::abort();
            }
        }
        const auto* inst = value.Inst();
        if (auto it = values[lane].find(inst); it != values[lane].end()) return it->second;
        const auto arg = [&](u32 index) { return self(self, inst->Arg(index), lane); };
        switch (inst->GetOpcode()) {
        case IR::Opcode::Phi:
            for (size_t i = 0; i < inst->NumArgs(); ++i)
                if (inst->PhiBlock(i) == predecessor[lane]) return arg(i);
            std::abort();
        case IR::Opcode::GetAttributeU32: {
            const auto attr = inst->Arg(0).Attribute();
            const auto& d = kernel.runtime.hw.cs.workgroup_size;
            const std::array local{lane % d[0], (lane / d[0]) % d[1], lane / (d[0] * d[1])};
            const auto component = inst->Arg(1).U32();
            if (attr == IR::Attribute::LocalInvocationId) return local.at(component);
            if (attr == IR::Attribute::LocalInvocationIndex) return lane;
            if (attr == IR::Attribute::GlobalInvocationId) return 3 * d.at(component) + local.at(component);
            std::abort();
        }
        case IR::Opcode::LaneId: return lane % kernel.profile.subgroup_size;
        case IR::Opcode::IAdd32: return u32(arg(0) + arg(1));
        case IR::Opcode::IMul32: return u32(arg(0) * arg(1));
        case IR::Opcode::BitwiseAnd32: return arg(0) & arg(1);
        case IR::Opcode::BitwiseXor32: return arg(0) ^ arg(1);
        case IR::Opcode::IEqual32: return arg(0) == arg(1);
        case IR::Opcode::ULessThan32: return arg(0) < arg(1);
        case IR::Opcode::LogicalAnd: return arg(0) && arg(1);
        case IR::Opcode::ReadFirstLane:
            return self(self, inst->Arg(0), lane / kernel.profile.subgroup_size * kernel.profile.subgroup_size);
        case IR::Opcode::Ballot: {
            const u32 begin = lane / kernel.profile.subgroup_size * kernel.profile.subgroup_size;
            u64 mask = 0;
            for (u32 i = begin; i < std::min(count, begin + kernel.profile.subgroup_size); ++i)
                if (self(self, inst->Arg(0), i)) mask |= u64(1) << (i - begin);
            return mask;
        }
        case IR::Opcode::BallotFindLsb: return std::countr_zero(arg(0));
        default: std::fprintf(stderr, "Unsupported pure IR opcode %u\n", u32(inst->GetOpcode())); std::abort();
        }
    };
    // A legal adversarial interleaving: run each invocation until it must wait
    // at a control barrier. Descending order exposes an odd lane reading before
    // the even lane that produces its value in a conditional block.
    for (u32 round = 0; round < 100; ++round) {
        u32 finished = 0;
        for (u32 lane = count; lane-- > 0;) {
            while (pc[lane] < code.size()) {
                const auto& step = code[pc[lane]];
                if (step.returns) { pc[lane] = code.size(); break; }
                if (step.block) {
                    predecessor[lane] = current[lane]; current[lane] = step.block; ++pc[lane];
                    continue;
                }
                if (!step.instruction) {
                    pc[lane] = pure(pure, step.condition, lane) ? pc[lane] + 1 : step.skip;
                    continue;
                }
                const auto* inst = step.instruction;
                if (inst->GetOpcode() == IR::Opcode::Barrier) { stopped[lane] = inst; break; }
                const auto arg = [&](u32 index) { return pure(pure, inst->Arg(index), lane); };
                switch (inst->GetOpcode()) {
                case IR::Opcode::Epilogue: break;
                case IR::Opcode::WriteSharedU32: shared.at(arg(0) / 4) = u32(arg(1)); break;
                case IR::Opcode::LoadSharedU32: values[lane][inst] = shared.at(arg(0) / 4); break;
                case IR::Opcode::SharedAtomicIAdd32: {
                    auto& word = shared.at(arg(0) / 4);
                    values[lane][inst] = word; word += u32(arg(1)); break;
                }
                case IR::Opcode::StoreBufferU32: result.output.at(arg(1) / 4) = u32(arg(2)); break;
                default: values[lane][inst] = pure(pure, IR::Value{const_cast<IR::Inst*>(inst)}, lane); break;
                }
                ++pc[lane];
            }
            finished += pc[lane] == code.size();
        }
        if (finished == count) return result;
        if (finished || !stopped[0] ||
            std::any_of(stopped.begin(), stopped.end(), [&](const auto* inst) { return inst != stopped[0]; })) {
            result.divergent_barrier = true; return result;
        }
        for (u32 lane = 0; lane < count; ++lane) { ++pc[lane]; stopped[lane] = nullptr; }
    }
    std::abort();
}

static bool MatchesExchange(const Result& result, u32 count) {
    if (result.divergent_barrier) return false;
    for (u32 lane = 0; lane < count; ++lane)
        if (result.output[lane * 2] != ((lane ^ 1) + 11) ||
            result.output[lane * 2 + 1] != ((lane ^ 1) + 111)) return false;
    return true;
}

int main() {
    u32 checked = 0, failures = 0, unsynchronized = 0;
    const auto check = [&](bool ok, const char* what, u32 count) {
        ++checked;
        if (!ok) { ++failures; std::fprintf(stderr, "FAIL: %s (%u invocations)\n", what, count); }
    };
    for (const auto dims : {std::array{16u, 1u, 1u}, std::array{8u, 4u, 1u}, std::array{4u, 4u, 4u}}) {
        for (const bool enabled : {false, true}) {
            Kernel kernel(dims); auto& block = kernel.NewBlock();
            IR::IREmitter ir(block); Exchange(ir, Index(ir, kernel)); kernel.Add(block); kernel.Apply(enabled);
            const bool correct = MatchesExchange(Run(kernel), kernel.Count());
            if (!enabled) { unsynchronized += !correct; check(!correct, "negative control exposes stale LDS", kernel.Count()); }
            else check(correct, "two shared-memory exchange rounds", kernel.Count());
        }
    }
    for (u32 count : {16u, 32u, 64u}) {
        for (bool uniform : {false, true}) {
            Kernel kernel({count, 1, 1}); BuildEarlyReturn(kernel, uniform); kernel.Apply();
            const auto result = Run(kernel);
            bool correct = !result.divergent_barrier;
            if (uniform) {
                correct &= MatchesExchange(result, count);
            } else {
                for (u32 lane = 0; lane < count; ++lane)
                    correct &= result.output[lane * 2] == (lane % 2 ? lane + 11 : 0);
            }
            check(correct, uniform ? "uniform early-return condition preserves required LDS barriers"
                                   : "partial early return does not create an incomplete barrier", count);
        }
        for (bool uniform : {false, true}) {
            Kernel kernel({count, 1, 1}); BuildPhiConditional(kernel, uniform); kernel.Apply();
            const auto result = Run(kernel);
            bool correct = !result.divergent_barrier;
            if (uniform) {
                correct &= MatchesExchange(result, count);
            } else {
                for (u32 lane = 0; lane < count; ++lane)
                    correct &= result.output[lane * 2] == ((lane & ~1u) + 11);
            }
            check(correct, uniform ? "Phi selected by uniform broadcast still synchronizes LDS"
                                   : "Phi of constants retains selecting branch divergence", count);
        }
        for (auto source : {Condition::LocalId, Condition::LocalIndex, Condition::GlobalId,
                            Condition::Lane, Condition::Mixed, Condition::Atomic}) {
            Kernel kernel({count, 1, 1}); BuildConditional(kernel, source); kernel.Apply();
            const auto result = Run(kernel);
            bool correct = !result.divergent_barrier;
            for (u32 lane = 0; lane < count; ++lane)
                correct &= result.output[lane * 2] == (source == Condition::Atomic ? 999 : ((lane & ~1u) + 11));
            check(correct, "divergent branch reconverges before LDS read", count);
        }
        for (auto source : {Condition::Broadcast, Condition::BroadcastLocal, Condition::Ballot}) {
            Kernel kernel({count, 1, 1}); BuildConditional(kernel, source); kernel.Apply();
            check(MatchesExchange(Run(kernel), count), "subgroup-uniform branch still synchronizes LDS", count);
        }
        Kernel kernel({count, 1, 1});
        auto& first = kernel.NewBlock(); auto& second = kernel.NewBlock();
        IR::IREmitter writer(first), reader(second);
        const auto index = Index(writer, kernel);
        // No synthetic epilogue after the store: real intermediate ASL blocks
        // may end on an LDS instruction. Its final barrier must follow it.
        writer.WriteShared(32, writer.IAdd(index, writer.Imm32(11u)),
                           IR::U32{writer.IMul(index, writer.Imm32(4u))});
        const auto neighbor = reader.BitwiseXor(index, reader.Imm32(1u));
        const auto value = reader.LoadShared(32, false, IR::U32{reader.IMul(neighbor, reader.Imm32(4u))});
        reader.StoreBufferU32(1, reader.Imm32(0u), reader.IMul(index, reader.Imm32(8u)), value, {});
        reader.Epilogue(); kernel.Add(first); kernel.Add(second); kernel.Apply();
        const auto cross_block = Run(kernel);
        bool correct = !cross_block.divergent_barrier;
        for (u32 lane = 0; lane < count; ++lane) correct &= cross_block.output[lane * 2] == ((lane ^ 1) + 11);
        check(correct, "store at end of a block is ordered before successor reads", count);
    }
    Kernel split({64, 1, 1}, 32); BuildConditional(split, Condition::SplitBroadcast); split.Apply();
    const auto result = Run(split);
    bool correct = !result.divergent_barrier;
    for (u32 lane = 0; lane < 64; ++lane) correct &= result.output[lane * 2] == ((lane & 31u) + 11);
    check(correct, "subgroup broadcast is divergent across two host subgroups", 64);
    std::printf("%s: %u production IR LDS cases; %u unsynchronized negative controls; %u failures\n",
                failures ? "FAIL" : "PASS", checked, unsynchronized, failures);
    return failures ? 1 : 0;
}
