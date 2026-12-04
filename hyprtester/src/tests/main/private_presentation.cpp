#include "../../shared.hpp"
#include "../../hyprctlCompat.hpp"
#include "../shared.hpp"
#include "tests.hpp"

TEST_CASE(private_presentation) {
    OK(getFromSocket("/eval hl.plugin.test.test_private_presentation_recovery()"));
    OK(getFromSocket("/eval hl.plugin.test.test_retained_sleep_scanout()"));
    OK(getFromSocket("/eval hl.plugin.test.test_retained_sleep_dpms()"));
}
