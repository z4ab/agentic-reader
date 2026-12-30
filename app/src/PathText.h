#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

class wxString;

// Paths as text and back. Nothing here throws for a name that is not valid
// text: Windows allows half a surrogate pair in a name, Linux any bytes.
namespace pathtext
{

// Strict: no overlong forms, no surrogates, nothing above U+10FFFF.
bool isUtf8(std::string_view text);

// The path in UTF-8, with U+FFFD for each part that is not valid text. Two
// paths can give the same text then, so check isText() before using it as a
// key or as the way back to the file.
std::string toUtf8(const std::filesystem::path& path);
// The same with '/' separators.
std::string toGenericUtf8(const std::filesystem::path& path);

// Whether toUtf8() gives the whole path.
bool isText(const std::filesystem::path& path);

// nullopt when `text` is not UTF-8.
std::optional<std::filesystem::path> fromUtf8(const std::string& text);

// What toUtf8() does with a name on Windows. Declared so that every system
// tests it.
std::string utf16ToUtf8(std::u16string_view text);

// toUtf8() for a label or a message. Never the way to a file: use toWx().
wxString toLabel(const std::filesystem::path& path);

// For wx functions that take or give a path. fromWx(toWx(path)) is `path` for
// every name, so a name that is not valid text has private characters. Use
// toLabel() for what the user sees.
wxString toWx(const std::filesystem::path& path);
std::filesystem::path fromWx(const wxString& path);

} // namespace pathtext
