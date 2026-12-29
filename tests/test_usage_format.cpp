// M12.1: text for the subscription usage field of the status bar.
//
// The spec names UsageFormat, "a pure function of the message and the current
// time", but no signature. Assumed interface, app/src/chat/UsageFormat.h (no wx
// types, never throws):
//
//   #include "agent/Protocol.h"
//   #include <cstdint>
//   #include <string>
//
//   namespace usageformat
//   {
//   // The usage text at `now` (Unix seconds) as UTF-8, such as
//   // "Usage: 5h 36%, resets 6:00 PM · 7d 18%, resets Nov 14". Reset times are
//   // in the process's local time zone (TZ). Empty when no window is left.
//   std::string line(const protocol::RateLimits& limits, std::int64_t now);
//   }
//
// Choices where the spec is silent:
//   - Month names and AM/PM are English, and hours and days have no leading
//     zero: "9:05 AM", "Dec 5".
//   - A reset exactly 24 hours away shows the date ("less than 24 hours away"
//     shows the time). The rule counts elapsed time, not calendar days.
//   - A window whose reset time equals `now` has reset, so it is left out.
//   - Rounding is to the nearest percent. An exact half is not tested.
//
// The status bar itself (empty at start, second event, timer, crash, settings
// restart) is checked by tests/acceptance/m12.1.steps.
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>

#include "agent/Protocol.h"
#include "chat/UsageFormat.h"

#include <cstdint>
#include <cstdlib>
#include <ctime>
#include <optional>
#include <string>

namespace
{

// US Eastern: UTC-5 in winter, UTC-4 in summer. Set before any test runs.
[[maybe_unused]] const bool kTimeZoneSet = [] {
#ifdef _WIN32
    _putenv_s("TZ", "EST5EDT");
    _tzset();
#else
    ::setenv("TZ", "EST5EDT,M3.2.0,M11.1.0", 1);
    ::tzset();
#endif
    return true;
}();

constexpr std::int64_t kMinute = 60;
constexpr std::int64_t kHour = 60 * kMinute;
constexpr std::int64_t kDay = 24 * kHour;

// Tue 2026-11-10 14:00:00 EST.
constexpr std::int64_t kNow = 1794337200;

protocol::RateLimitWindow window(double utilization, std::int64_t resetsAt)
{
    protocol::RateLimitWindow w;
    w.utilization = utilization;
    w.resetsAt = resetsAt;
    return w;
}

std::string both(const protocol::RateLimitWindow& fiveHour,
                 const protocol::RateLimitWindow& sevenDay, std::int64_t now = kNow)
{
    protocol::RateLimits limits;
    limits.fiveHour = fiveHour;
    limits.sevenDay = sevenDay;
    return usageformat::line(limits, now);
}

std::string fiveHourOnly(double utilization, std::int64_t resetsAt, std::int64_t now = kNow)
{
    protocol::RateLimits limits;
    limits.fiveHour = window(utilization, resetsAt);
    return usageformat::line(limits, now);
}

std::string sevenDayOnly(double utilization, std::int64_t resetsAt, std::int64_t now = kNow)
{
    protocol::RateLimits limits;
    limits.sevenDay = window(utilization, resetsAt);
    return usageformat::line(limits, now);
}

} // namespace

TEST_CASE("both windows give the text from the spec")
{
    // U+00B7 MIDDLE DOT is C2 B7 in UTF-8.
    CHECK(both(window(0.36, kNow + 4 * kHour), window(0.18, kNow + 4 * kDay))
          == "Usage: 5h 36%, resets 6:00 PM \xC2\xB7 7d 18%, resets Nov 14");
}

TEST_CASE("a reset less than 24 hours away shows the local time")
{
    CHECK(fiveHourOnly(0.5, kNow + 1) == "Usage: 5h 50%, resets 2:00 PM");
    CHECK(fiveHourOnly(0.5, kNow + 19 * kHour + 5 * kMinute) == "Usage: 5h 50%, resets 9:05 AM");
    CHECK(fiveHourOnly(0.5, kNow + 10 * kHour) == "Usage: 5h 50%, resets 12:00 AM");
    CHECK(fiveHourOnly(0.5, kNow + 22 * kHour) == "Usage: 5h 50%, resets 12:00 PM");
    // The rule depends on the time left, not on which window it is.
    CHECK(sevenDayOnly(0.5, kNow + 4 * kHour) == "Usage: 7d 50%, resets 6:00 PM");
}

TEST_CASE("a later reset shows the local date")
{
    CHECK(sevenDayOnly(0.5, kNow + 25 * kDay) == "Usage: 7d 50%, resets Dec 5");
    // Nov 14 20:00 EST is already Nov 15 in UTC.
    CHECK(sevenDayOnly(0.5, kNow + 4 * kDay + 6 * kHour) == "Usage: 7d 50%, resets Nov 14");
    CHECK(fiveHourOnly(0.5, kNow + 4 * kDay) == "Usage: 5h 50%, resets Nov 14");
}

TEST_CASE("the format changes at exactly 24 hours")
{
    CHECK(sevenDayOnly(0.5, kNow + kDay - 1) == "Usage: 7d 50%, resets 1:59 PM");
    CHECK(sevenDayOnly(0.5, kNow + kDay) == "Usage: 7d 50%, resets Nov 11");
    CHECK(sevenDayOnly(0.5, kNow + kDay + 1) == "Usage: 7d 50%, resets Nov 11");
}

TEST_CASE("daylight saving time is applied")
{
    // Wed 2026-07-01 12:00:00 EDT, 16:00 UTC.
    constexpr std::int64_t summer = 1782921600;
    CHECK(fiveHourOnly(0.5, summer + 3 * kHour, summer) == "Usage: 5h 50%, resets 3:00 PM");
}

TEST_CASE("percent is rounded to a whole number")
{
    const std::int64_t reset = kNow + 4 * kHour;
    CHECK(fiveHourOnly(0.0, reset) == "Usage: 5h 0%, resets 6:00 PM");
    CHECK(fiveHourOnly(0.004, reset) == "Usage: 5h 0%, resets 6:00 PM");
    CHECK(fiveHourOnly(0.006, reset) == "Usage: 5h 1%, resets 6:00 PM");
    CHECK(fiveHourOnly(0.364, reset) == "Usage: 5h 36%, resets 6:00 PM");
    CHECK(fiveHourOnly(0.366, reset) == "Usage: 5h 37%, resets 6:00 PM");
    // 0.29 * 100 is 28.999... in binary floating point.
    CHECK(fiveHourOnly(0.29, reset) == "Usage: 5h 29%, resets 6:00 PM");
    CHECK(fiveHourOnly(0.999, reset) == "Usage: 5h 100%, resets 6:00 PM");
    CHECK(fiveHourOnly(1.0, reset) == "Usage: 5h 100%, resets 6:00 PM");
}

TEST_CASE("a null window is left out")
{
    CHECK(fiveHourOnly(0.36, kNow + 4 * kHour) == "Usage: 5h 36%, resets 6:00 PM");
    CHECK(sevenDayOnly(0.18, kNow + 4 * kDay) == "Usage: 7d 18%, resets Nov 14");
}

TEST_CASE("a window whose reset time has passed is left out")
{
    const auto fiveHour = window(0.36, kNow + 4 * kHour);
    const auto sevenDay = window(0.18, kNow + 4 * kDay);
    const std::string onlySevenDay = "Usage: 7d 18%, resets Nov 14";

    // The same message, formatted again as time passes.
    CHECK(both(fiveHour, sevenDay, fiveHour.resetsAt - 1)
          == "Usage: 5h 36%, resets 6:00 PM \xC2\xB7 " + onlySevenDay.substr(7));
    CHECK(both(fiveHour, sevenDay, fiveHour.resetsAt) == onlySevenDay);
    CHECK(both(fiveHour, sevenDay, fiveHour.resetsAt + 1) == onlySevenDay);
    CHECK(both(fiveHour, window(0.18, kNow - 1)) == "Usage: 5h 36%, resets 6:00 PM");
}

TEST_CASE("no window left gives an empty text")
{
    CHECK(usageformat::line(protocol::RateLimits{}, kNow).empty());
    CHECK(both(window(0.36, kNow - kDay), window(0.18, kNow - 1)).empty());
    CHECK(fiveHourOnly(0.36, kNow - 1).empty());
}
