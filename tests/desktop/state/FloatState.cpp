#include <desktop/state/FloatState.hpp>

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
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
    EXPECT_EQ(sizes.find("some app", Vector2D{800, 600})->size, Vector2D(1000, 700));
    EXPECT_EQ(sizes.find("some app", Vector2D{300, 400})->size, Vector2D(320, 500));
    EXPECT_EQ(sizes.likely("some app")->size, Vector2D(1000, 700));
    // The app restores the size it closed with.
    EXPECT_EQ(sizes.find("some app", Vector2D{1000, 701})->size, Vector2D(1000, 700));
    EXPECT_FALSE(sizes.find("some app", Vector2D{640, 480}));

    std::filesystem::remove_all(DIR);
}

TEST(FloatState, KeepsMaximizedApartFromTheSize) {
    const auto DIR = std::filesystem::path{testing::TempDir()} / ("window-maximized-" + std::to_string(getpid()));
    std::filesystem::create_directories(DIR);
    const auto PATH = (DIR / "sizes").string();
    std::ofstream(PATH) << "800 600 1200 900 some app\n"; // written before maximized was kept

    {
        CFloatStateCache sizes(PATH);
        EXPECT_FALSE(sizes.find("some app", Vector2D{800, 600})->maximized);
        sizes.remember({.appID = "some app", .asked = {300, 400}, .size = {1000, 700}, .maximized = true});
        sizes.save();
    }

    const CFloatStateCache sizes(PATH);
    EXPECT_TRUE(sizes.find("some app", Vector2D{300, 400})->maximized);
    EXPECT_EQ(sizes.find("some app", Vector2D{300, 400})->size, Vector2D(1000, 700));
    EXPECT_FALSE(sizes.find("some app", Vector2D{800, 600})->maximized);
    // The window closed last wins over a larger one when it was maximized.
    EXPECT_EQ(sizes.likely("some app")->size, Vector2D(1000, 700));
    EXPECT_TRUE(sizes.likely("some app")->maximized);

    std::filesystem::remove_all(DIR);
}
