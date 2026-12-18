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

TEST(ScanoutColor, trialResetClearsPrivateFrameAndLockedWake) {
    struct SSignal {
        int  eotf = 2;
        bool wide = true;
        void setHDRMetadata(int value) {
            eotf = value;
        }
        void setWideColorGamut(bool value) {
            wide = value;
        }
    };

    SSignal state;
    ScanoutColor::stageSDRReset(state, true, false, 1, 1);
    EXPECT_EQ(state.eotf, 0);
    EXPECT_FALSE(state.wide);

    // Replayed connector state on wake must not resurrect either property.
    state.wide = true;
    ScanoutColor::stageSDRReset(state, true, false, 1, 1);
    EXPECT_EQ(state.eotf, 0);
    EXPECT_FALSE(state.wide);

    SSignal confirmed;
    ScanoutColor::stageSDRReset(confirmed, false, true, 1, 1);
    ScanoutColor::stageSDRReset(confirmed, true, false, 0, 0);
    EXPECT_EQ(confirmed.eotf, 2);
    EXPECT_TRUE(confirmed.wide);
}
