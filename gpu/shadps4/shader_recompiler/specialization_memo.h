// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <cstdint>

namespace Shader {

enum class SpecializationMemoProbe { Unchecked, Checked, Mismatch, Disabled };

// Validation is lazy: ordinary hits do not build a specialization. Once a
// program disagrees with its memo, that program uses full lookup for the rest
// of the session; the failing hit must also take the full lookup immediately.
struct SpecializationMemoValidation {
    static constexpr std::uint64_t SampleInterval = 1024;
    std::uint64_t candidates{};
    bool disabled{};

    template <typename Matches>
    SpecializationMemoProbe Probe(int mode, Matches&& matches) {
        if (disabled || mode == 0) {
            return SpecializationMemoProbe::Disabled;
        }
        ++candidates;
        const bool check = mode == 2 ||
            (mode == 3 && (candidates == 1 || candidates % SampleInterval == 0));
        if (!check) {
            return SpecializationMemoProbe::Unchecked;
        }
        if (matches()) {
            return SpecializationMemoProbe::Checked;
        }
        disabled = true;
        return SpecializationMemoProbe::Mismatch;
    }
};

} // namespace Shader
