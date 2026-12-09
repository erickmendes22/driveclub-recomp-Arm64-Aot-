// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <span>

#include "common/types.h"

namespace Common {

/// The PM4 decoder installs this hook while gathering a draw's guest data.
/// Worker threads and the Vulkan recording thread have no hook.
class OrderedGuestReads {
public:
    struct Range {
        VAddr address;
        u64 size;
    };
    using Wait = void (*)(void*, std::span<const Range>);

    OrderedGuestReads() = default;
    OrderedGuestReads(void* context, Wait wait) : context{context}, wait{wait}, previous{current} {
        current = this;
    }
    ~OrderedGuestReads() {
        if (wait) {
            current = previous;
        }
    }
    OrderedGuestReads(const OrderedGuestReads&) = delete;
    OrderedGuestReads& operator=(const OrderedGuestReads&) = delete;

    static bool Active() { return current != nullptr; }

    static void Before(const void* address, u64 size) {
        if (auto* order = current) [[unlikely]] {
            const Range range{reinterpret_cast<VAddr>(address), size};
            order->wait(order->context, std::span{&range, 1});
        }
    }

    static void BeforeRanges(std::span<const Range> ranges) {
        if (auto* order = current; order && !ranges.empty()) [[unlikely]] {
            order->wait(order->context, ranges);
        }
    }

private:
    static inline thread_local const OrderedGuestReads* current{};
    void* context{};
    Wait wait{};
    const OrderedGuestReads* previous{};
};

} // namespace Common
