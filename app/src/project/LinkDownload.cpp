#include "project/LinkDownload.h"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <optional>
#include <system_error>

namespace fs = std::filesystem;

namespace
{
constexpr std::size_t kSniffBytes = 1024;
const std::string kPdfExtension = ".pdf";

std::string lowered(std::string text)
{
    std::transform(text.begin(), text.end(), text.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}

// The offset just after "http://" or "https://", or nullopt for another scheme.
std::optional<std::size_t> afterScheme(const std::string& url)
{
    const std::string start = lowered(url.substr(0, 8));
    if (start.rfind("http://", 0) == 0)
        return 7;
    if (start == "https://")
        return 8;
    return std::nullopt;
}

int hexValue(char c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return -1;
}

// A '%' that does not start a valid escape stays as it is.
std::string percentDecoded(const std::string& text)
{
    std::string out;
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '%' && i + 2 < text.size() && hexValue(text[i + 1]) >= 0
            && hexValue(text[i + 2]) >= 0) {
            out += static_cast<char>(hexValue(text[i + 1]) * 16 + hexValue(text[i + 2]));
            i += 2;
        } else {
            out += text[i];
        }
    }
    return out;
}

std::string trimmed(const std::string& text)
{
    const auto isSpace = [](unsigned char c) { return std::isspace(c) != 0; };
    const auto first = std::find_if_not(text.begin(), text.end(), isSpace);
    const auto last = std::find_if_not(text.rbegin(), text.rend(), isSpace).base();
    return first < last ? std::string(first, last) : std::string();
}

fs::path pathFromUtf8(const std::string& text)
{
    return fs::path(std::u8string(text.begin(), text.end()));
}

// The first kSniffBytes of the file. Empty when it cannot be read.
std::string fileStart(const fs::path& file)
{
    std::ifstream in(file, std::ios::binary);
    std::string bytes(kSniffBytes, '\0');
    in.read(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    bytes.resize(static_cast<std::size_t>(in.gcount()));
    return bytes;
}
} // namespace

bool isDownloadableUrl(const std::string& url)
{
    const auto isBad = [](unsigned char c) { return c <= 0x20 || c == 0x7f; };
    if (std::any_of(url.begin(), url.end(), isBad))
        return false;
    const std::optional<std::size_t> hostStart = afterScheme(url);
    if (!hostStart)
        return false;
    const std::size_t hostEnd = url.find_first_of("/?#", *hostStart);
    const std::size_t hostLength =
        (hostEnd == std::string::npos ? url.size() : hostEnd) - *hostStart;
    return hostLength > 0;
}

std::string fileNameFromUrl(const std::string& url)
{
    // Any scheme, or none: a rejected link still fills in the name, so Download
    // is enabled and pressing it explains what is wrong with the link.
    const std::size_t schemeEnd = url.find("://");
    const std::size_t hostStart = schemeEnd == std::string::npos ? 0 : schemeEnd + 3;
    const std::string withoutQuery = url.substr(0, url.find_first_of("?#", hostStart));
    const std::size_t pathStart = withoutQuery.find('/', hostStart);
    if (pathStart == std::string::npos)
        return {};
    const std::string segment = withoutQuery.substr(withoutQuery.rfind('/') + 1);
    const std::string name = percentDecoded(segment);
    if (name == "." || name == ".." || name.find_first_of(std::string("/\\\0", 3)) != std::string::npos)
        return {};
    return name;
}

FileNameCheck checkFileName(const std::string& typed, const fs::path& folder)
{
    std::string name = trimmed(typed);
    if (name.empty())
        return {{}, "Enter a file name."};
    if (name == "." || name == "..")
        return {{}, "\"" + name + "\" is not a file name."};
    if (name.find_first_of("/\\") != std::string::npos)
        return {{}, "The file name cannot contain / or \\."};
    const bool forbidden = std::any_of(name.begin(), name.end(), [](unsigned char c) {
        return c < 0x20 || std::string("<>:\"|?*").find(static_cast<char>(c)) != std::string::npos;
    });
    if (forbidden)
        return {{}, "The file name cannot contain < > : \" | ? or *."};

    const bool hasExtension = name.size() >= kPdfExtension.size()
        && lowered(name.substr(name.size() - kPdfExtension.size())) == kPdfExtension;
    if (!hasExtension)
        name += kPdfExtension;

    // symlink_status, so a dangling link counts as taken too.
    std::error_code ec;
    if (fs::exists(fs::symlink_status(folder / pathFromUtf8(name), ec)))
        return {{}, "\"" + name + "\" already exists in this folder. Choose another name."};
    return {name, {}};
}

bool looksLikePdf(const fs::path& file)
{
    return fileStart(file).find("%PDF-") != std::string::npos;
}

bool looksLikeHtml(const fs::path& file)
{
    const std::string start = lowered(fileStart(file));
    return start.find("<html") != std::string::npos
        || start.find("<!doctype html") != std::string::npos;
}
