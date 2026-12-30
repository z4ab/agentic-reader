#include "pdf/PdfBytes.h"

#include <cstddef>
#include <fstream>
#include <system_error>

std::optional<std::vector<char>> readPdfBytes(const std::filesystem::path& path)
{
    std::error_code ec;
    const std::uintmax_t size = std::filesystem::file_size(path, ec);
    if (ec)
        return std::vector<char>();
    if (size > kMaxPdfBytes)
        return std::nullopt;
    std::vector<char> bytes(static_cast<std::size_t>(size));
    std::ifstream in(path, std::ios::binary);
    in.read(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    // Less when the file was cut meanwhile.
    bytes.resize(static_cast<std::size_t>(in.gcount()));
    return bytes;
}
