// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <span>
#include <vector>

#include <spirv/unified1/spirv.hpp11>
#include "common/types.h"

namespace Shader::Backend::SPIRV {

// Work on a copy of an internally translated shader. The caller has checked
// color targets and side effects. Recheck execution metadata so warm-up can
// use the unchanged original cache format, including binaries from older builds.
inline std::vector<u32> WithEarlyFragmentTests(std::span<const u32> words) {
    if (words.size() < 5 || words.front() != spv::MagicNumber) {
        return {};
    }

    u32 entry = 0;
    size_t insert = 0;
    for (size_t i = 5; i < words.size();) {
        const u32 count = words[i] >> 16;
        if (count == 0 || count > words.size() - i) {
            return {};
        }
        const auto op = spv::Op(words[i] & 0xffff);
        switch (op) {
        case spv::Op::OpEntryPoint:
            if (entry || count < 4 || words[i + 1] != u32(spv::ExecutionModel::Fragment)) {
                return {};
            }
            entry = words[i + 2];
            insert = i + count;
            break;
        case spv::Op::OpExecutionMode:
            if (count < 3) {
                return {};
            }
            switch (spv::ExecutionMode(words[i + 2])) {
            case spv::ExecutionMode::DepthReplacing:
            case spv::ExecutionMode::StencilRefReplacingEXT:
            case spv::ExecutionMode::EarlyFragmentTests:
            case spv::ExecutionMode::EarlyAndLateFragmentTestsAMD:
            case spv::ExecutionMode::PostDepthCoverage:
                return {};
            default:
                break;
            }
            break;
        case spv::Op::OpCapability:
            if (count < 2) {
                return {};
            }
            switch (spv::Capability(words[i + 1])) {
            case spv::Capability::GroupNonUniform:
            case spv::Capability::GroupNonUniformVote:
            case spv::Capability::GroupNonUniformArithmetic:
            case spv::Capability::GroupNonUniformBallot:
            case spv::Capability::GroupNonUniformShuffle:
            case spv::Capability::GroupNonUniformShuffleRelative:
            case spv::Capability::GroupNonUniformClustered:
            case spv::Capability::GroupNonUniformQuad:
                return {};
            default:
                break;
            }
            break;
        case spv::Op::OpDecorate:
        case spv::Op::OpMemberDecorate: {
            const u32 decoration = op == spv::Op::OpDecorate ? 2 : 3;
            if (count <= decoration) {
                return {};
            }
            if (words[i + decoration] == u32(spv::Decoration::BuiltIn)) {
                if (count <= decoration + 1) {
                    return {};
                }
                switch (spv::BuiltIn(words[i + decoration + 1])) {
                case spv::BuiltIn::HelperInvocation:
                case spv::BuiltIn::SampleMask:
                case spv::BuiltIn::FragDepth:
                case spv::BuiltIn::FragStencilRefEXT:
                    return {};
                default:
                    break;
                }
            }
            break;
        }
        case spv::Op::OpKill:
        case spv::Op::OpTerminateInvocation:
        case spv::Op::OpDemoteToHelperInvocation:
        case spv::Op::OpIsHelperInvocationEXT:
        case spv::Op::OpBeginInvocationInterlockEXT:
            return {};
        default:
            break;
        }
        i += count;
    }
    if (!entry) {
        return {};
    }
    std::vector<u32> result;
    result.reserve(words.size() + 3);
    result.insert(result.end(), words.begin(), words.begin() + insert);
    result.insert(result.end(), {(3u << 16) | u32(spv::Op::OpExecutionMode), entry,
                                 u32(spv::ExecutionMode::EarlyFragmentTests)});
    result.insert(result.end(), words.begin() + insert, words.end());
    return result;
}

} // namespace Shader::Backend::SPIRV
