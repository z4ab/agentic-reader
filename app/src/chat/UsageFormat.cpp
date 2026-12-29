#include "chat/UsageFormat.h"

#include <cmath>
#include <ctime>
#include <optional>

namespace usageformat
{
namespace
{
constexpr std::int64_t kDaySeconds = 24 * 60 * 60;
// English whatever the locale, like the rest of the UI.
const char* const kMonths[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun",
                               "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};

bool toLocal(std::int64_t seconds, std::tm& out)
{
    const auto time = static_cast<std::time_t>(seconds);
#ifdef _WIN32
    return localtime_s(&out, &time) == 0;
#else
    return localtime_r(&time, &out) != nullptr;
#endif
}

std::string timeText(const std::tm& t)
{
    const int hour = t.tm_hour % 12 == 0 ? 12 : t.tm_hour % 12;
    return std::to_string(hour) + (t.tm_min < 10 ? ":0" : ":") + std::to_string(t.tm_min)
        + (t.tm_hour < 12 ? " AM" : " PM");
}

std::string dateText(const std::tm& t)
{
    return std::string(kMonths[t.tm_mon]) + " " + std::to_string(t.tm_mday);
}

// Appends one window to `text`, or nothing when it has none to show.
void append(std::string& text, const char* label,
            const std::optional<protocol::RateLimitWindow>& window, std::int64_t now)
{
    if (!window || window->resetsAt <= now)
        return;
    std::tm local{};
    if (!toLocal(window->resetsAt, local))
        return;
    text += text.empty() ? "Usage: " : " \xC2\xB7 "; // U+00B7 MIDDLE DOT
    text += label;
    text += " " + std::to_string(std::llround(window->utilization * 100)) + "%, resets ";
    text += window->resetsAt - now < kDaySeconds ? timeText(local) : dateText(local);
}
} // namespace

std::string line(const protocol::RateLimits& limits, std::int64_t now)
{
    std::string text;
    append(text, "5h", limits.fiveHour, now);
    append(text, "7d", limits.sevenDay, now);
    return text;
}

} // namespace usageformat
