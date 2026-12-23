#include <desktop/state/FloatState.hpp>

#include <gtest/gtest.h>

#include <filesystem>
#include <unistd.h>

using namespace Desktop;

TEST(FloatState, KeepsTheClosedSizeAcrossRestarts) {
    const auto DIR = std::filesystem::path{testing::TempDir()} / ("window-sizes-" + std::to_string(getpid()));
    std::filesystem::create_directories(DIR);
    const auto PATH = (DIR / "sizes").string();

    {
        CFloatStateCache sizes(PATH);
        sizes.remember({.appID = "some app", .asked = {800, 600}, .size = {1000, 700}});
        sizes.remember({.appID = "some app", .asked = {300, 400}, .size = {320, 500}});
        for (int i = 0; i < 300; ++i)
            sizes.remember({.appID = "other", .asked = Vector2D(100 + i * 10, 100), .size = {500, 500}});
        sizes.save();
    }

    const CFloatStateCache sizes(PATH);
    EXPECT_EQ(sizes.find("some app", Vector2D{800, 600}), Vector2D(1000, 700));
    EXPECT_EQ(sizes.find("some app", Vector2D{300, 400}), Vector2D(320, 500));
    EXPECT_EQ(sizes.largest("some app"), Vector2D(1000, 700));
    // The app restores the size it closed with.
    EXPECT_EQ(sizes.find("some app", Vector2D{1000, 701}), Vector2D(1000, 700));
    EXPECT_EQ(sizes.find("some app", Vector2D{640, 480}), std::nullopt);

    std::filesystem::remove_all(DIR);
}
