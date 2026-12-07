#include <helpers/OutputPower.hpp>

#include <gtest/gtest.h>

#include <memory>
#include <vector>

namespace {
    struct SOutput {
        bool m_dpmsStatus = true;
    };

    std::vector<std::shared_ptr<SOutput>> outputs(std::initializer_list<bool> power) {
        std::vector<std::shared_ptr<SOutput>> result;
        for (bool on : power)
            result.push_back(std::make_shared<SOutput>(SOutput{on}));
        return result;
    }
}

TEST(OutputPower, noOutputsCountsAsLit) {
    EXPECT_FALSE(OutputPower::allOff(outputs({})));
}

TEST(OutputPower, anyLitOutputKeepsTheSessionLit) {
    EXPECT_FALSE(OutputPower::allOff(outputs({true})));
    EXPECT_FALSE(OutputPower::allOff(outputs({false, true})));
}

TEST(OutputPower, everyOutputOffIsDark) {
    EXPECT_TRUE(OutputPower::allOff(outputs({false})));
    EXPECT_TRUE(OutputPower::allOff(outputs({false, false})));
}

TEST(OutputPower, darkChecksRunTenTimesLessOften) {
    using namespace std::chrono_literals;
    EXPECT_EQ(OutputPower::checkInterval(1500ms, false), 1500ms);
    EXPECT_EQ(OutputPower::checkInterval(1500ms, true), 15000ms);
    EXPECT_EQ(OutputPower::checkInterval(500ms, true), 5000ms);
}
