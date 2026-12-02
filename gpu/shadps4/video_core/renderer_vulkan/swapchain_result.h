// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <vulkan/vulkan_core.h>

namespace Vulkan {

// VK_SUBOPTIMAL_KHR still accepts the image. Recreation is maintenance, not
// evidence of a missed frame; keep these facts separate for FPS and startup.
struct SwapchainPresentResult {
    bool accepted;
    bool recreate;

    static constexpr SwapchainPresentResult From(VkResult result, bool pending_recreation = false,
                                                 bool recreate_suboptimal = true) {
        return {result == VK_SUCCESS || result == VK_SUBOPTIMAL_KHR,
                pending_recreation || (recreate_suboptimal && result == VK_SUBOPTIMAL_KHR) ||
                    result == VK_ERROR_OUT_OF_DATE_KHR};
    }

    constexpr bool CountsGameFrame(bool new_game_frame) const {
        return accepted && new_game_frame;
    }
};

} // namespace Vulkan
