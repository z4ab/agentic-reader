#include "PathText.h"

#include <wx/strconv.h>
#include <wx/string.h>

#include <cstddef>

namespace fs = std::filesystem;

namespace pathtext
{

namespace
{

const char* const kReplacement = "\xEF\xBF\xBD"; // U+FFFD

// The size of the character at the start of `text`, or 0 when it is not valid.
std::size_t charSize(std::string_view text)
{
    const auto byte = [&](std::size_t i) { return static_cast<unsigned char>(text[i]); };
    const unsigned char lead = byte(0);
    if (lead < 0x80)
        return 1;
    const std::size_t size = lead >= 0xC2 && lead <= 0xDF ? 2
        : lead >= 0xE0 && lead <= 0xEF                    ? 3
        : lead >= 0xF0 && lead <= 0xF4                    ? 4
                                                          : 0;
    if (size == 0 || text.size() < size)
        return 0;
    for (std::size_t i = 1; i < size; ++i)
        if ((byte(i) & 0xC0) != 0x80)
            return 0;
    // Overlong forms, surrogates, and what is above U+10FFFF.
    if ((lead == 0xE0 && byte(1) < 0xA0) || (lead == 0xED && byte(1) > 0x9F)
        || (lead == 0xF0 && byte(1) < 0x90) || (lead == 0xF4 && byte(1) > 0x8F))
        return 0;
    return size;
}

void append(std::string& out, char32_t c)
{
    if (c < 0x80) {
        out += static_cast<char>(c);
        return;
    }
    if (c < 0x800) {
        out += static_cast<char>(0xC0 | (c >> 6));
    } else {
        if (c < 0x10000) {
            out += static_cast<char>(0xE0 | (c >> 12));
        } else {
            out += static_cast<char>(0xF0 | (c >> 18));
            out += static_cast<char>(0x80 | ((c >> 12) & 0x3F));
        }
        out += static_cast<char>(0x80 | ((c >> 6) & 0x3F));
    }
    out += static_cast<char>(0x80 | (c & 0x3F));
}

#ifdef _WIN32

std::string nativeToUtf8(const std::wstring& name)
{
    return utf16ToUtf8(std::u16string(name.begin(), name.end()));
}

#else

std::string nativeToUtf8(const std::string& name)
{
    std::string out;
    out.reserve(name.size());
    for (std::string_view rest = name; !rest.empty();) {
        const std::size_t size = charSize(rest);
        if (size == 0)
            out += kReplacement;
        else
            out += rest.substr(0, size);
        rest.remove_prefix(size == 0 ? 1 : size);
    }
    return out;
}

// Gives each byte that is not UTF-8 a private character and back, as wxGTK does
// for the names in its file dialogs. Valid names are plain UTF-8.
const wxMBConvUTF8& nameConv()
{
    static const wxMBConvUTF8 conv(wxMBConvUTF8::MAP_INVALID_UTF8_TO_PUA);
    return conv;
}

#endif

} // namespace

bool isUtf8(std::string_view text)
{
    while (!text.empty()) {
        const std::size_t size = charSize(text);
        if (size == 0)
            return false;
        text.remove_prefix(size);
    }
    return true;
}

std::string utf16ToUtf8(std::u16string_view text)
{
    std::string out;
    out.reserve(text.size());
    for (std::size_t i = 0; i < text.size(); ++i) {
        const char32_t unit = text[i];
        if (unit < 0xD800 || unit > 0xDFFF) {
            append(out, unit);
        } else if (unit <= 0xDBFF && i + 1 < text.size() && text[i + 1] >= 0xDC00
                   && text[i + 1] <= 0xDFFF) {
            append(out, 0x10000 + ((unit - 0xD800) << 10) + (text[i + 1] - 0xDC00));
            ++i;
        } else {
            out += kReplacement;
        }
    }
    return out;
}

std::string toUtf8(const fs::path& path)
{
    return nativeToUtf8(path.native());
}

std::string toGenericUtf8(const fs::path& path)
{
    return nativeToUtf8(path.generic_string<fs::path::value_type>());
}

bool isText(const fs::path& path)
{
#ifdef _WIN32
    const std::optional<fs::path> back = fromUtf8(toUtf8(path));
    return back && back->native() == path.native();
#else
    return isUtf8(path.native());
#endif
}

std::optional<fs::path> fromUtf8(const std::string& text)
{
    if (!isUtf8(text))
        return std::nullopt;
    return fs::path(std::u8string(text.begin(), text.end()));
}

wxString toLabel(const fs::path& path)
{
    return wxString::FromUTF8(toUtf8(path));
}

wxString toWx(const fs::path& path)
{
#ifdef _WIN32
    return wxString(path.native());
#else
    return wxString(path.c_str(), nameConv());
#endif
}

fs::path fromWx(const wxString& path)
{
#ifdef _WIN32
    return fs::path(path.ToStdWstring());
#else
    const wxCharBuffer name = path.mb_str(nameConv());
    return name ? fs::path(name.data()) : fs::path();
#endif
}

} // namespace pathtext
