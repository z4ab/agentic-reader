#pragma once

#include <filesystem>
#include <string>

// The checks of File > Open Link. No wx types, so tests can use them without a
// GUI. Links and names are UTF-8.

// True for an http or https link with a host and no whitespace or control
// characters. Anything else, such as file://, must not reach the network code.
bool isDownloadableUrl(const std::string& url);

// The link's last path segment, percent-decoded, without the query or
// fragment. Works on a link isDownloadableUrl() rejects too. Empty when there
// is none or it decodes to something that cannot be a file name.
std::string fileNameFromUrl(const std::string& url);

struct FileNameCheck
{
    std::string name;  // the name to save as, ending in .pdf. Empty on error.
    std::string error; // why `typed` cannot be used. Empty on success.
};

// Trims `typed` and appends ".pdf" if missing, because the project panel only
// lists PDFs. Rejects an empty name, a path, a character Windows forbids, and
// a name that already exists in `folder`.
FileNameCheck checkFileName(const std::string& typed, const std::filesystem::path& folder);

// True when "%PDF-" appears in the first 1024 bytes of the file.
bool looksLikePdf(const std::filesystem::path& file);

// True when "<html" or "<!doctype html", in any letter case, appears in the
// first 1024 bytes of the file.
bool looksLikeHtml(const std::filesystem::path& file);
