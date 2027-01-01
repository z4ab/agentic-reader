#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <vector>

// poppler opens a file by its name in UTF-8. A file whose name is not valid
// text (pathtext::isText()) is given to it as bytes instead: this reads the
// whole file. The view, the renderer and the search each hold a copy, so a file
// over kMaxPdfBytes is refused: nullopt. Empty when the file cannot be read.
// Throws std::bad_alloc when the memory does not suffice.
constexpr std::uintmax_t kMaxPdfBytes = 256 * 1024 * 1024;
std::optional<std::vector<char>> readPdfBytes(const std::filesystem::path& path);
