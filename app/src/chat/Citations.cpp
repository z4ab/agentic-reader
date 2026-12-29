#include "chat/Citations.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <iterator>

namespace citations
{

namespace
{

constexpr std::string_view kScheme = "page:";
constexpr std::size_t kMaxPageDigits = 6;

bool isDigit(char c)
{
    return c >= '0' && c <= '9';
}

bool isAsciiLetter(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

bool isP(char c)
{
    return c == 'p' || c == 'P';
}

bool isContinuationByte(char c)
{
    return (static_cast<unsigned char>(c) & 0xC0) == 0x80;
}

struct CodePoint
{
    char32_t value;
    std::size_t size; // 0 if the bytes are not valid UTF-8
};

// Decodes the first character of non-empty text.
CodePoint decode(std::string_view text)
{
    constexpr CodePoint invalid{0, 0};
    const auto lead = static_cast<unsigned char>(text[0]);
    if (lead < 0x80)
        return {lead, 1};
    const std::size_t size = lead >= 0xF0 ? 4 : lead >= 0xE0 ? 3 : 2;
    if (lead < 0xC2 || lead > 0xF4 || text.size() < size)
        return invalid;
    char32_t value = lead & (0x7Fu >> size);
    for (std::size_t i = 1; i < size; ++i) {
        if (!isContinuationByte(text[i]))
            return invalid;
        value = (value << 6) | (static_cast<unsigned char>(text[i]) & 0x3Fu);
    }
    return {value, size};
}

// Non-ASCII spaces, punctuation and symbols that occur in replies. Every other
// non-ASCII character counts as a letter.
bool isNonAsciiMark(char32_t c)
{
    struct Range
    {
        char32_t first;
        char32_t last;
    };
    static constexpr Range kMarks[] = {
        {0x0080, 0x00A9},   {0x00AB, 0x00B4}, // Latin-1 without the ordinal
        {0x00B6, 0x00B9},   {0x00BB, 0x00BF}, // indicators and the micro sign
        {0x00D7, 0x00D7},   {0x00F7, 0x00F7}, // multiplication, division
        {0x060C, 0x060C},   {0x061B, 0x061B}, // Arabic comma, semicolon
        {0x061F, 0x061F},   {0x06D4, 0x06D4}, // Arabic question mark, full stop
        {0x0964, 0x0965},                     // danda
        {0x2000, 0x2070},   {0x2074, 0x207E}, // general punctuation, superscripts
        {0x2080, 0x208E},   {0x20A0, 0x20CF}, // subscripts, currency
        {0x2190, 0x2BFF},                     // arrows, mathematics, shapes
        {0x2E00, 0x2E7F},                     // supplemental punctuation
        {0x3000, 0x3004},   {0x3008, 0x3020}, // CJK spaces, stops and brackets
        {0xFE0F, 0xFE0F},                     // emoji variation selector
        {0xFEFF, 0xFEFF},   {0xFF01, 0xFF0F}, // byte order mark, fullwidth marks
        {0xFF1A, 0xFF20},   {0xFF3B, 0xFF3E},
        {0xFF5B, 0xFF65},   {0xFFFD, 0xFFFD}, // replacement character
        {0x1F000, 0x1FAFF},                   // emoji
    };
    return std::any_of(std::begin(kMarks), std::end(kMarks),
                       [c](const Range& r) { return c >= r.first && c <= r.last; });
}

// Invalid UTF-8 counts as a letter: it may be half of one, and a missing link
// does less harm than a wrong one.
bool isLetter(const CodePoint& c)
{
    if (c.size == 1)
        return isAsciiLetter(static_cast<char>(c.value));
    return c.size == 0 || !isNonAsciiMark(c.value);
}

bool canStartAt(std::string_view run, std::size_t pos)
{
    if (pos == 0)
        return true;
    const char before = run[pos - 1];
    if (static_cast<unsigned char>(before) < 0x80) {
        return !isAsciiLetter(before) && !isDigit(before) &&
               std::string_view("_/\\.-").find(before) == std::string_view::npos;
    }
    // Step back to the lead byte, at most 4 bytes in valid UTF-8.
    std::size_t lead = pos - 1;
    while (lead > 0 && pos - lead < 4 && isContinuationByte(run[lead]))
        --lead;
    const CodePoint c = decode(run.substr(lead, pos - lead));
    return c.size == pos - lead && !isLetter(c);
}

bool canEndAt(std::string_view run, std::size_t pos)
{
    if (pos == run.size())
        return true;
    const char after = run[pos];
    if (after == '.' || after == ',')
        return pos + 1 == run.size() || !isDigit(run[pos + 1]);
    return !isDigit(after) && after != '_' && !isLetter(decode(run.substr(pos)));
}

std::size_t skipSpaces(std::string_view run, std::size_t pos)
{
    while (pos < run.size() && run[pos] == ' ')
        ++pos;
    return pos;
}

// The size of the first of the given strings that the text starts with, or 0.
template <std::size_t N>
std::size_t prefixSize(std::string_view text, const std::array<std::string_view, N>& options)
{
    for (const std::string_view option : options) {
        if (text.starts_with(option))
            return option.size();
    }
    return 0;
}

// The optional space between "p." and the number.
std::size_t skipCitationSpace(std::string_view run, std::size_t pos)
{
    static constexpr std::array<std::string_view, 4> kSingle = {
        "\n", "\xC2\xA0", "&nbsp;", "\xE2\x80\xAF"}; // U+00A0, U+202F
    const std::size_t size = prefixSize(run.substr(pos), kSingle);
    return size > 0 ? pos + size : skipSpaces(run, pos);
}

struct PageNumber
{
    int value;
    std::size_t end;
};

std::optional<PageNumber> pageNumberAt(std::string_view text, std::size_t pos)
{
    if (pos >= text.size() || !isDigit(text[pos]) || text[pos] == '0')
        return std::nullopt;
    PageNumber number{0, pos};
    while (number.end < text.size() && isDigit(text[number.end])) {
        if (number.end - pos == kMaxPageDigits)
            return std::nullopt;
        number.value = number.value * 10 + (text[number.end] - '0');
        ++number.end;
    }
    return number;
}

// The end of a range whose first number ends at pos.
std::optional<std::size_t> rangeEnd(std::string_view run, std::size_t pos)
{
    static constexpr std::array<std::string_view, 3> kDashes = {
        "-", "\xE2\x80\x93", "\xE2\x80\x94"}; // U+2013, U+2014
    pos = skipSpaces(run, pos);
    const std::size_t dash = prefixSize(run.substr(pos), kDashes);
    if (dash == 0)
        return std::nullopt;
    const auto last = pageNumberAt(run, skipSpaces(run, pos + dash));
    if (!last || !canEndAt(run, last->end))
        return std::nullopt;
    return last->end;
}

// The citation that starts at pos: its target page and where its text ends.
std::optional<PageNumber> citationAt(std::string_view run, std::size_t pos)
{
    if (!isP(run[pos]) || !canStartAt(run, pos))
        return std::nullopt;
    ++pos;
    if (pos < run.size() && isP(run[pos]))
        ++pos;
    if (pos == run.size() || run[pos] != '.')
        return std::nullopt;
    const auto first = pageNumberAt(run, skipCitationSpace(run, pos + 1));
    if (!first)
        return std::nullopt;
    if (const auto end = rangeEnd(run, first->end))
        return PageNumber{first->value, *end};
    if (!canEndAt(run, first->end))
        return std::nullopt;
    return first;
}

// Appends text that holds no tags, with its citations linked.
void appendRun(std::string& out, std::string_view run)
{
    std::size_t copied = 0;
    std::size_t pos = 0;
    while (pos < run.size()) {
        const auto citation = citationAt(run, pos);
        if (!citation) {
            ++pos;
            continue;
        }
        out += run.substr(copied, pos - copied);
        out += "<a href=\"";
        out += href(Target{citation->value});
        out += "\">";
        out += run.substr(pos, citation->end - pos);
        out += "</a>";
        pos = copied = citation->end;
    }
    out += run.substr(copied);
}

// Counts the open elements whose text must stay as it is.
class ProtectedElements
{
public:
    // tag is the text between "<" and ">".
    void visit(std::string_view tag)
    {
        const bool closing = tag.starts_with('/');
        if (closing)
            tag.remove_prefix(1);
        const std::string_view name = tag.substr(0, tag.find_first_of(" \t\r\n/"));
        for (std::size_t i = 0; i < kNames.size(); ++i) {
            if (name != kNames[i])
                continue;
            if (!closing)
                ++m_open[i];
            else if (m_open[i] > 0)
                --m_open[i];
        }
    }

    bool any() const
    {
        return std::any_of(m_open.begin(), m_open.end(), [](std::size_t n) { return n > 0; });
    }

private:
    static constexpr std::array<std::string_view, 3> kNames = {"a", "code", "pre"};
    std::array<std::size_t, 3> m_open{};
};

} // namespace

std::string linkify(std::string_view html)
{
    std::string out;
    out.reserve(html.size() + html.size() / 8);
    ProtectedElements open;
    while (!html.empty()) {
        const std::string_view run = html.substr(0, html.find('<'));
        if (open.any())
            out += run;
        else
            appendRun(out, run);
        html.remove_prefix(run.size());

        // md4c escapes ">" in attribute values, so the first one ends the tag.
        const std::size_t close = html.find('>');
        if (close == std::string_view::npos) {
            out += html;
            break;
        }
        open.visit(html.substr(1, close - 1));
        out += html.substr(0, close + 1);
        html.remove_prefix(close + 1);
    }
    return out;
}

std::string href(const Target& target)
{
    return std::string(kScheme) + std::to_string(target.page);
}

std::optional<Target> parseHref(std::string_view href)
{
    if (!href.starts_with(kScheme))
        return std::nullopt;
    const auto number = pageNumberAt(href, kScheme.size());
    if (!number || number->end != href.size())
        return std::nullopt;
    return Target{number->value};
}

} // namespace citations
