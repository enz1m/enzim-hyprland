#include <helpers/ScreenCorners.hpp>
#include <gtest/gtest.h>
using ScreenCorners::Vector2D;

TEST(ScreenCorners, projectsOntoEachArcWithoutDrift) {
    const Vector2D origin{-1200, 40};
    const Vector2D size{1200, 1920};
    for (double x : {0., size.x}) {
        for (double y : {0., size.y}) {
            const auto corner = origin + Vector2D{x, y};
            const auto point = ScreenCorners::project(corner, origin, size, ScreenCorners::RADIUS);
            EXPECT_NEAR(std::abs(point.x - corner.x), ScreenCorners::RADIUS - ScreenCorners::RADIUS / std::sqrt(2.), 1e-8);
            EXPECT_NEAR(std::abs(point.y - corner.y), ScreenCorners::RADIUS - ScreenCorners::RADIUS / std::sqrt(2.), 1e-8);
            EXPECT_LT(point.distanceSq(ScreenCorners::project(point, origin, size, ScreenCorners::RADIUS)), 1e-12);
            EXPECT_EQ(corner, ScreenCorners::project(corner, origin, size, 0));
        }
    }
    const auto edge = origin + Vector2D{0, 100};
    EXPECT_EQ(edge, ScreenCorners::project(edge, origin, size, ScreenCorners::RADIUS));
}

TEST(ScreenCorners, selectsPanelsIndependently) {
    for (int policy = 0; policy < 4; ++policy) {
        for (auto name : {"eDP-1", "LVDS-1", "DSI-2"})
            EXPECT_EQ(ScreenCorners::selected(policy, name), bool(policy & 1));
        for (auto name : {"DP-1", "HDMI-A-1", "WAYLAND-1", "Virtual-1"})
            EXPECT_EQ(ScreenCorners::selected(policy, name), bool(policy & 2));
    }
}
