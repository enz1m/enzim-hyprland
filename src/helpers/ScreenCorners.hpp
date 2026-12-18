#pragma once

#include <algorithm>
#include <cmath>
#include <string_view>
#include <hyprutils/math/Vector2D.hpp>

namespace ScreenCorners {
    using Hyprutils::Math::Vector2D;

    inline constexpr double RADIUS = 26;

    inline bool selected(int policy, std::string_view connector) {
        const bool internal = connector.starts_with("eDP-") || connector.starts_with("LVDS-") || connector.starts_with("DSI-");
        return policy & (internal ? 1 : 2);
    }

    inline Vector2D project(Vector2D point, Vector2D origin, Vector2D size, double radius) {
        radius = std::min({radius, size.x / 2, size.y / 2});
        if (radius <= 0)
            return point;

        const auto local = point - origin;
        const auto delta = local - Vector2D{std::clamp(local.x, radius, size.x - radius), std::clamp(local.y, radius, size.y - radius)};
        const auto squared = delta.x * delta.x + delta.y * delta.y;
        if (squared <= radius * radius)
            return point;

        return point - delta * (1.0 - radius / std::sqrt(squared));
    }
}
