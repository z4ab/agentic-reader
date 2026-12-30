#pragma once

#include "pdf/PageLayout.h"

#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <vector>

// A place in the same document.
struct PdfTarget
{
    // 0-based.
    int page;
    // Page points from the top of the page as displayed, the convention of PointPts.
    // Unset when the destination names no top position or the page is shown on its side.
    std::optional<double> y;
};

// One entry of the contents tree. At most one of `target` and `uri` is set.
struct OutlineEntry
{
    // UTF-8, on one line, cut at 4096 bytes. Empty only for an entry with children.
    std::string title;
    std::optional<PdfTarget> target;
    std::string uri;
    // Whether the file asks to show the children at first.
    bool open;
    std::vector<OutlineEntry> children;
};

// One clickable area of a page. Exactly one of `target` and a non-empty `uri` is set.
struct PdfLink
{
    // Clipped to the page and never empty.
    RectPts rect;
    std::optional<PdfTarget> target;
    std::string uri;
};

// Reads the outline and the links of one PDF from its own open copy of the file.
// Page indices are 0-based.
//
// URIs are untrusted text from the file. Check them before opening one. Those longer than
// 8192 bytes are dropped.
//
// Not thread-safe. Use each instance from one thread only, as with PdfDocument.
class PdfLinks
{
public:
    // Returns nullptr for a missing file, a file that is not a PDF, a wrong
    // password, and when the file does not fit in memory or readPdfBytes()
    // refuses it. `password` is tried as both the user and the owner password.
    static std::unique_ptr<PdfLinks> open(const std::filesystem::path& path,
                                          const std::string& password);

    ~PdfLinks();

    PdfLinks(const PdfLinks&) = delete;
    PdfLinks& operator=(const PdfLinks&) = delete;

    // The contents tree, cut at 32 levels and after reading 10,000 entries.
    // Empty when the file has none.
    std::vector<OutlineEntry> outline() const;

    // The page's links in file order. Empty for an invalid page.
    std::vector<PdfLink> links(int page) const;

private:
    struct Impl;

    explicit PdfLinks(std::unique_ptr<Impl> impl);

    std::unique_ptr<Impl> m_impl;
};
