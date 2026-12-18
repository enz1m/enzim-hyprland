#include <gtest/gtest.h>
#include "output/ScanoutColor.hpp"

TEST(ScanoutColor, manualHDRIsLocalToEachOutput) {
    using ScanoutColor::needsComposition;
    // The same SDR game remains eligible on the neighbouring SDR monitor.
    EXPECT_FALSE(needsComposition(false, false, false, false, false));
    EXPECT_TRUE(needsComposition(false, true, false, false, false));
    EXPECT_TRUE(needsComposition(false, true, true, false, false));
    EXPECT_TRUE(needsComposition(false, true, true, false, true));
    EXPECT_TRUE(needsComposition(false, false, true, false, false));
    EXPECT_TRUE(needsComposition(false, false, false, true, false));
    EXPECT_TRUE(needsComposition(false, false, false, false, true));
    EXPECT_FALSE(needsComposition(true, false, false, false, true));
}
