#pragma once
#include <cstdint>
using TickType_t = std::uint32_t;
// One tick is one millisecond here, so the trace holds the delays in ms.
#define pdMS_TO_TICKS(ms) static_cast<TickType_t>(ms)
