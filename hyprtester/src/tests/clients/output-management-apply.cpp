#include "../../Log.hpp"
#include "../../hyprctlCompat.hpp"
#include "../shared.hpp"
#include "build.hpp"
#include "tests.hpp"

#include <chrono>
#include <format>
#include <string>
#include <thread>

#include <hyprutils/os/Process.hpp>
#include <hyprutils/utils/ScopeGuard.hpp>

using namespace Hyprutils::OS;
using namespace Hyprutils::Utils;

static constexpr const char* TEST_OUTPUT = "HYPRTEST-OUTPUT-APPLY";

static int                   applyOutput(int x, int transform) {
    CProcess process(std::format("{}/output-management-apply", binaryDir), {TEST_OUTPUT, std::to_string(x), "0", std::to_string(transform), "1000"});
    process.addEnv("WAYLAND_DISPLAY", WLDISPLAY);

    if (!process.runSync()) {
        NLog::log("{}Failed to run output-management-apply helper", Colors::RED);
        return -1;
    }

    NLog::log("{}output-management-apply: {}", Colors::YELLOW, process.stdOut());
    return process.exitCode();
}

TEST_CASE(outputManagementApplySucceedsWithoutFrames) {
    CScopeGuard guard = {[&]() { getFromSocket(std::format("/output remove {}", TEST_OUTPUT)); }};

    OK(getFromSocket(std::format("/eval hl.monitor({{ output = \"{}\", mode = \"1280x720@60\", position = \"auto-right\", scale = \"1\" }})", TEST_OUTPUT)));
    OK(getFromSocket(std::format("/output create headless {}", TEST_OUTPUT)));

    // Let the new output finish its frames, so the apply below arrives while nothing renders.
    std::this_thread::sleep_for(std::chrono::seconds(1));

    ASSERT(applyOutput(20000, 1), 0);
    ASSERT_CONTAINS(getFromSocket("/monitors"), "transform: 1");

    std::this_thread::sleep_for(std::chrono::seconds(1));

    ASSERT(applyOutput(20000, 0), 0);
}
