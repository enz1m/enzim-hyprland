#include "../../shared.hpp"
#include "../../hyprctlCompat.hpp"
#include "../shared.hpp"
#include "tests.hpp"

TEST_CASE(private_presentation) {
    OK(getFromSocket("/eval hl.plugin.test.test_private_presentation_recovery()"));
}
