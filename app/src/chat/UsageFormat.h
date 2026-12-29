#pragma once

#include "agent/Protocol.h"

#include <cstdint>
#include <string>

// Text for the subscription usage field of the status bar. Never throws.
namespace usageformat
{

// The usage at `now` (Unix seconds) as UTF-8, such as
// "Usage: 5h 36%, resets 6:00 PM · 7d 18%, resets Nov 14". A reset less than
// 24 hours away shows the local time, a later one the local date. Leaves out a
// window that is not known or whose reset time has passed. Empty when neither
// is left.
std::string line(const protocol::RateLimits& limits, std::int64_t now);

} // namespace usageformat
