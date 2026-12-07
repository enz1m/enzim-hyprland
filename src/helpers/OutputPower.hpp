#pragma once

#include <algorithm>
#include <chrono>
#include <ranges>

namespace OutputPower {
    // Whether every output is powered off. A session without outputs counts as lit.
    template <typename Monitors>
    bool allOff(const Monitors& monitors) {
        return !std::ranges::empty(monitors) && std::ranges::none_of(monitors, [](const auto& m) { return static_cast<bool>(m->m_dpmsStatus); });
    }

    // Interval for a periodic check that only matters while some output is lit. Whoever owns
    // the check re-arms it at the lit interval when an output powers on.
    constexpr std::chrono::milliseconds checkInterval(std::chrono::milliseconds lit, bool dark) {
        return dark ? lit * 10 : lit;
    }
}
