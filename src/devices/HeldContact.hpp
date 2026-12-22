#pragma once

#include "../helpers/memory/Memory.hpp"

#include <cstdint>
#include <variant>

class CTabletTool;

// A finger or pen tip that is still down, as a client names it by the serial of its down event.
using HeldContact = std::variant<int32_t /* touch ID */, WP<CTabletTool>>;
