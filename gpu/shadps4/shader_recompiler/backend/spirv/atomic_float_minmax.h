// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <sirit/sirit.h>

namespace Shader::Backend::SPIRV {

// The integer fallback must execute exactly one atomic operation. OpSelect only
// selects a result: evaluating both operands also performs both memory writes,
// which corrupts the value and can return the result of the other atomic.
// Keep the context templated so EmitContext::AddLabel updates its current block.
// This retains the existing integer ordering fallback for non-NaN inputs;
// native floating-point atomics remain preferred when the device supports them.
template <class Context>
Sirit::Id EmitFloatAtomicMinMaxFallback(Context& ctx, Sirit::Id u32_type, Sirit::Id bool_type,
                                      Sirit::Id pointer, Sirit::Id scope, Sirit::Id semantics,
                                      Sirit::Id value_bits, bool minimum) {
    const auto sign = ctx.OpBitwiseAnd(u32_type, value_bits, ctx.Constant(u32_type, 0x80000000u));
    const auto negative = ctx.OpINotEqual(bool_type, sign, ctx.Constant(u32_type, 0u));
    const auto negative_block = ctx.OpLabel();
    const auto positive_block = ctx.OpLabel();
    const auto merge = ctx.OpLabel();
    ctx.OpSelectionMerge(merge, spv::SelectionControlMask::MaskNone);
    ctx.OpBranchConditional(negative, negative_block, positive_block);

    ctx.AddLabel(negative_block);
    const auto negative_result = minimum
        ? ctx.OpAtomicUMax(u32_type, pointer, scope, semantics, value_bits)
        : ctx.OpAtomicUMin(u32_type, pointer, scope, semantics, value_bits);
    ctx.OpBranch(merge);

    ctx.AddLabel(positive_block);
    const auto positive_result = minimum
        ? ctx.OpAtomicSMin(u32_type, pointer, scope, semantics, value_bits)
        : ctx.OpAtomicSMax(u32_type, pointer, scope, semantics, value_bits);
    ctx.OpBranch(merge);

    ctx.AddLabel(merge);
    return ctx.OpPhi(u32_type, negative_result, negative_block, positive_result, positive_block);
}

} // namespace Shader::Backend::SPIRV
