#include <protocols/types/DataDevice.hpp>

#include <gtest/gtest.h>

TEST(Protocols, dragActionPrefersModifierThenDestinationThenCopy) {
    constexpr uint32_t NONE = WL_DATA_DEVICE_MANAGER_DND_ACTION_NONE;
    constexpr uint32_t COPY = WL_DATA_DEVICE_MANAGER_DND_ACTION_COPY;
    constexpr uint32_t MOVE = WL_DATA_DEVICE_MANAGER_DND_ACTION_MOVE;
    constexpr uint32_t ASK  = WL_DATA_DEVICE_MANAGER_DND_ACTION_ASK;

    EXPECT_EQ(selectDndAction(COPY | MOVE, COPY, MOVE), COPY);
    EXPECT_EQ(selectDndAction(COPY | MOVE, MOVE, COPY), MOVE);
    EXPECT_EQ(selectDndAction(COPY | MOVE, NONE, MOVE), MOVE);
    EXPECT_EQ(selectDndAction(COPY | MOVE | ASK, NONE, NONE), COPY);
    EXPECT_EQ(selectDndAction(COPY | MOVE | ASK, NONE, ASK), ASK);
    EXPECT_EQ(selectDndAction(COPY, MOVE, MOVE), COPY);
    EXPECT_EQ(selectDndAction(MOVE, COPY, COPY), MOVE);
    EXPECT_EQ(selectDndAction(ASK, NONE, COPY), NONE);
    EXPECT_EQ(selectDndAction(NONE, MOVE, MOVE), NONE);
}
