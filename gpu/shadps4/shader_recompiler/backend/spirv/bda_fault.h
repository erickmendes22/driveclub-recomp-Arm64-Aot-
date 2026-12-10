// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <sirit/sirit.h>

namespace Shader::Backend::SPIRV {

// Multiple invocations can report different pages in the same bitmap word.
// A load/or/store loses reports when those invocations read the same old word.
inline void EmitBdaPageFault(Sirit::Module& ctx, Sirit::Id u32_type, Sirit::Id pointer,
                             Sirit::Id page_mask) {
    const auto scope = ctx.Constant(u32_type, static_cast<unsigned>(spv::Scope::Device));
    const auto semantics = ctx.Constant(u32_type, 0u);
    ctx.OpAtomicOr(u32_type, pointer, scope, semantics, page_mask);
}

} // namespace Shader::Backend::SPIRV
