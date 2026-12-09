#!/usr/bin/env python3
"""Inject a memo collision into the real GetProgram lookup/repair control flow.

The synthetic shader types deliberately give two distinct specializations an
equal memo key. Production code must reject that hit, select/compile the right
module immediately, and stop trusting only the affected program's memo.
"""
import argparse
import os
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
SOURCE = "gpu/shadps4/video_core/renderer_vulkan/vk_pipeline_cache.cpp"

STUBS = r'''
#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <mutex>
#include <optional>
#include <ranges>
#include <shared_mutex>
#include <tuple>
#include <vector>
#include "shader_recompiler/specialization_memo.h"
using u64 = unsigned long long;
using u32 = unsigned;
#define LOG_WARNING(...) ((void)0)
namespace vk { using ShaderModule = unsigned; }
unsigned built_specs{}, compiled_modules{}, bindings_added{};
bool exact_keys = false;
namespace Shader {
struct Params { unsigned value; unsigned code{}; };
struct Info {
    unsigned value{};
    u64 pgm_hash{0x12345678};
    Info() = default;
    Info(int, int, const Params& params) : value(params.value) {}
    void AddBindings(auto& binding) const { ++binding; ++bindings_added; }
};
struct StageSpecialization {
    unsigned value{};
    std::optional<int> fetch_shader_data;
    StageSpecialization() = default;
    StageSpecialization(const Info& info, int, const auto&, unsigned) : value(info.value) { ++built_specs; }
    bool operator==(const StageSpecialization& other) const { return value == other.value; }
};
struct StageSpecializationKey {
    unsigned value{};
    static bool Supported(const Info&) { return true; }
    static unsigned Key(const Info& info) { return 55 + (exact_keys ? info.value : 0); }
    void Build(const Info& info, int, unsigned, bool = false) { value = Key(info); }
    using FetchView = std::optional<const int*>;
    bool Matches(const Info& info, int, unsigned, FetchView* = nullptr, bool* = nullptr) const {
        return value == Key(info);
    }
    bool operator==(const StageSpecializationKey&) const = default;
};
}
struct Program {
    struct Module { vk::ShaderModule module; Shader::StageSpecialization spec; u64 cache_hash{}; };
    Shader::Info info;
    std::vector<Module> modules;
    size_t last_used{};
#ifdef TEST_TWO_MEMO_KEYS
    struct MemoEntry {
        Shader::StageSpecializationKey key{};
        unsigned end{};
        size_t permutation = ~size_t{0};
    };
    std::array<MemoEntry, 2> memo{{{Shader::StageSpecializationKey{55}, 1, 0}, {}}};
    unsigned memo_recent = 0;
    void SetCachedEnd(unsigned end) { memo[memo_recent].end = end; }
    bool MemoDisabled() const { return memo_validation.disabled; }
#else
    Shader::StageSpecializationKey memo_key{55};
    unsigned memo_end{1};
    bool memo_valid{true};
    void SetCachedEnd(unsigned end) { memo_end = end; }
    bool MemoDisabled() const { return memo_validation.disabled && !memo_valid; }
#endif
    Shader::SpecializationMemoValidation memo_validation;
    void AddPermut(vk::ShaderModule module, Shader::StageSpecialization spec, u64 hash) {
        modules.push_back({module, std::move(spec), hash});
    }
};
u64 RegisterShaderMeta(const Shader::Info&, const std::optional<int>&,
                      const Shader::StageSpecialization& spec, u64) { return 300 + spec.value; }
struct Harness {
    std::shared_mutex programs_mutex;
    enum SwStage { Vertex, Compute };
    struct Selection {
        bool worker{};
        const Program* fetch_program{};
        size_t fetch_permutation{};
        std::optional<int> owned_fetch_shader;
    } sel;
    std::pair<vk::ShaderModule, u64> CompileModule(Shader::Info& info, int, unsigned, size_t, unsigned& binding) {
        ++compiled_modules;
        ++binding;
        ++bindings_added;
        return {100 + info.value, 200 + info.value};
    }
    using Result = std::tuple<const Shader::Info*, vk::ShaderModule, std::optional<int>, u64>;
    unsigned last_binding{};
    Result Lookup(std::unique_ptr<Program>& program) {
        auto& info = program->info;
        const int runtime_info = 0, hw_stage = 0;
        const struct { unsigned uniform_buffer_max_range{}; } profile;
        const SwStage sw_stage = SwStage::Vertex;
        const Shader::Params params{info.value};
        unsigned binding{};
        struct SaveBinding {
            unsigned& output;
            const unsigned& binding;
            ~SaveBinding() { output = binding; }
        } save{last_binding, binding};
'''

TEST = r'''
};
unsigned checks{}, failures{};
void Check(bool ok, const char* message) {
    ++checks;
    if (!ok) { ++failures; std::printf("FAIL: %s\n", message); }
}
int main() {
    Harness harness;
    auto program = std::make_unique<Program>();
    for (const unsigned value : {0u, 1u, 2u}) {
        Shader::StageSpecialization spec;
        spec.value = value;
        spec.fetch_shader_data = 20 + value;
        program->AddPermut((value + 1) * 11, spec, value + 1);
    }
    program->info.value = 1; // memo still points to incompatible permutation 0
    const auto first = harness.Lookup(program);
    Check(std::get<1>(first) == 22, "mismatching memo selects correct existing module immediately");
#ifdef TEST_FETCH_SELECTION
    Check(harness.sel.fetch_program == program.get() && harness.sel.fetch_permutation == 1,
          "selected fetch data belongs to the repaired permutation");
#endif
    Check(program->MemoDisabled(),
          "only the mismatching program stops trusting memo entries");
    Check(built_specs == 1 && compiled_modules == 0 && bindings_added == 1,
          "repair reuses its checked specialization and advances bindings once");
    program->info.value = 2;
    const auto next = harness.Lookup(program);
    Check(std::get<1>(next) == 33 && built_specs == 2 && bindings_added == 2,
          "later calls use full specialization lookup after mismatch");
    program->info.value = 3;
    const auto compiled = harness.Lookup(program);
    Check(std::get<1>(compiled) == 103 && compiled_modules == 1 && bindings_added == 3,
          "missing repaired permutation compiles instead of returning stale module");
    Check(program->modules.size() == 4 && program->MemoDisabled(),
          "newly compiled permutation does not reenable suspect memo");
    auto unaffected = std::make_unique<Program>();
    unaffected->AddPermut(77, Shader::StageSpecialization{}, 7);
    Check(std::get<1>(harness.Lookup(unaffected)) == 77 && !unaffected->memo_validation.disabled,
          "an unrelated correct program retains memo reuse");
    Check(harness.last_binding == 1, "checked cache hit advances the complete binding range");
    const unsigned before_hit = bindings_added;
    Check(std::get<1>(harness.Lookup(unaffected)) == 77 && harness.last_binding == 1,
          "ordinary cache hit preserves the binding range");
    if (std::atoi(std::getenv("BB_SPEC_MEMO")) == 3) {
        Check(bindings_added == before_hit, "ordinary unsampled hit avoids descriptor recount");
    }
    auto bad_end = std::make_unique<Program>();
    bad_end->AddPermut(88, Shader::StageSpecialization{}, 8);
    bad_end->SetCachedEnd(99);
    Check(std::get<1>(harness.Lookup(bad_end)) == 88 && harness.last_binding == 1 &&
              bad_end->MemoDisabled(),
          "sampled hit repairs incorrect cached end bindings immediately");
#ifdef TEST_TWO_MEMO_KEYS
    exact_keys = true;
    auto alternating = std::make_unique<Program>();
    alternating->AddPermut(11, Shader::StageSpecialization{}, 11);
    Shader::StageSpecialization second;
    second.value = 1;
    alternating->AddPermut(22, second, 22);
    alternating->info.value = 1;
    Check(std::get<1>(harness.Lookup(alternating)) == 22, "second key caches its own permutation");
    const auto before_alternation = bindings_added;
    for (unsigned value : {0u, 1u, 0u, 1u}) {
        alternating->info.value = value;
        Check(std::get<1>(harness.Lookup(alternating)) == (value + 1) * 11 &&
                  harness.last_binding == 1 && !alternating->MemoDisabled(),
              "alternate key selects its own shader and advances the binding range");
    }
    if (std::atoi(std::getenv("BB_SPEC_MEMO")) == 3) {
        Check(bindings_added <= before_alternation + 1,
              "alternation reuses both keys without recounting on ordinary hits");
    }
#endif
    std::printf("%s: %u actual GetProgram memo-repair checks, %u failures\n",
                failures ? "FAIL" : "PASS", checks, failures);
    return failures ? 1 : 0;
}
'''


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--baseline-ref")
    parser.add_argument("--expect-failure", action="store_true")
    parser.add_argument("--cxx", default="c++")
    args = parser.parse_args()
    text = (subprocess.check_output(["git", "show", f"{args.baseline_ref}:{SOURCE}"],
                                   cwd=ROOT, text=True) if args.baseline_ref
            else (ROOT / SOURCE).read_text())
    two_keys = "program->memo_recent" in text
    start = text.index("    static const int spec_memo = []" if two_keys
                       else "    // bbport: BB_SPEC_MEMO")
    end = text.index("\nstd::optional<vk::ShaderModule> PipelineCache::ReplaceShader", start)
    stubs = ("#define TEST_TWO_MEMO_KEYS\n" if two_keys else "") + STUBS
    selection = ""
    helper = text.find("    const auto select = [&](const Program& program", 0, start)
    if helper != -1:
        selection = text[helper:text.index("\n    if (sel.worker)", helper)]
        stubs = "#define TEST_FETCH_SELECTION\n" + stubs.replace(
            "vk::ShaderModule, std::optional<int>, u64>", "vk::ShaderModule, u64>")
    generated = stubs + selection + text[start:end] + TEST
    with tempfile.TemporaryDirectory(prefix="driveclub-memo-") as directory:
        source, executable = Path(directory) / "probe.cpp", Path(directory) / "probe"
        source.write_text(generated)
        subprocess.run([args.cxx, "-std=c++20", "-O1", "-pthread", "-I", str(ROOT / "gpu/shadps4"),
                        str(source), "-o", str(executable)], check=True)
        for mode in (2, 3):
            env = dict(os.environ, BB_SPEC_MEMO=str(mode))
            result = subprocess.run([str(executable)], env=env, check=False)
            expected = 1 if args.expect_failure else 0
            if result.returncode != expected:
                raise SystemExit(f"memo mode {mode}: expected exit {expected}, got {result.returncode}")


if __name__ == "__main__":
    main()
