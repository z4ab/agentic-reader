// Tests for the checks of File > Open Link. The dialog and the download itself
// are driven headless by tests/acceptance/m11.1.sh.
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>

#include "project/LinkDownload.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>

namespace fs = std::filesystem;

namespace
{
struct TempFolder
{
    fs::path path;

    TempFolder()
    {
        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        path = fs::temp_directory_path() / ("link_download_" + std::to_string(stamp));
        fs::create_directories(path);
    }
    ~TempFolder()
    {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
    fs::path write(const std::string& name, const std::string& content) const
    {
        const fs::path file = path / name;
        std::ofstream(file, std::ios::binary) << content;
        return file;
    }
};
} // namespace

TEST_CASE("only http and https links with a host are accepted")
{
    CHECK(isDownloadableUrl("https://example.com/notes.pdf"));
    CHECK(isDownloadableUrl("http://example.com"));
    CHECK(isDownloadableUrl("HTTPS://example.com/a.pdf"));
    CHECK(isDownloadableUrl("http://127.0.0.1:8000/a.pdf?x=1"));

    CHECK_FALSE(isDownloadableUrl(""));
    CHECK_FALSE(isDownloadableUrl("example.com/notes.pdf"));
    CHECK_FALSE(isDownloadableUrl("file:///etc/passwd"));
    CHECK_FALSE(isDownloadableUrl("ftp://example.com/notes.pdf"));
    CHECK_FALSE(isDownloadableUrl("http://"));
    CHECK_FALSE(isDownloadableUrl("https:///notes.pdf"));
    CHECK_FALSE(isDownloadableUrl("https://example.com/my notes.pdf"));
    CHECK_FALSE(isDownloadableUrl("https://example.com/a\nb.pdf"));
}

TEST_CASE("the name comes from the link's last path segment")
{
    CHECK(fileNameFromUrl("https://example.com/notes.pdf") == "notes.pdf");
    CHECK(fileNameFromUrl("https://example.com/a/b/week%201.pdf") == "week 1.pdf");
    CHECK(fileNameFromUrl("https://example.com/notes.pdf?download=1#page=2") == "notes.pdf");
    CHECK(fileNameFromUrl("https://example.com/100%.pdf") == "100%.pdf");
    CHECK(fileNameFromUrl("https://example.com/caf%C3%A9.pdf") == "café.pdf");
    CHECK(fileNameFromUrl("https://example.com/ends%2") == "ends%2");
    CHECK(fileNameFromUrl("https://example.com/x%41") == "xA");

    CHECK(fileNameFromUrl("https://example.com").empty());
    CHECK(fileNameFromUrl("https://example.com/").empty());
    CHECK(fileNameFromUrl("https://example.com/dir/").empty());
    CHECK(fileNameFromUrl("https://example.com?file=a/b.pdf").empty());
    CHECK(fileNameFromUrl("not a link").empty());
    // A rejected link still gives a name, so Download can explain the problem.
    CHECK(fileNameFromUrl("file:///etc/hostname") == "hostname");
    CHECK(fileNameFromUrl("example.com/notes.pdf") == "notes.pdf");
    CHECK(fileNameFromUrl("file:///").empty());
    // Decoded names that would leave the folder give no suggestion.
    CHECK(fileNameFromUrl("https://example.com/..%2F..%2Fsecret.pdf").empty());
    CHECK(fileNameFromUrl("https://example.com/..%5Csecret.pdf").empty());
    CHECK(fileNameFromUrl("https://example.com/%2E%2E").empty());
    CHECK(fileNameFromUrl("https://example.com/a%00b.pdf").empty());
}

TEST_CASE("checkFileName normalizes usable names")
{
    TempFolder folder;
    CHECK(checkFileName("notes.pdf", folder.path).name == "notes.pdf");
    CHECK(checkFileName("notes", folder.path).name == "notes.pdf");
    CHECK(checkFileName("  notes  ", folder.path).name == "notes.pdf");
    CHECK(checkFileName("NOTES.PDF", folder.path).name == "NOTES.PDF");
    CHECK(checkFileName("week 1.final", folder.path).name == "week 1.final.pdf");
    CHECK(checkFileName("café", folder.path).name == "café.pdf");
    CHECK(checkFileName("notes", folder.path).error.empty());
}

TEST_CASE("checkFileName rejects names that cannot be saved")
{
    TempFolder folder;
    for (const char* bad : {"", "   ", ".", "..", "../notes.pdf", "a/b.pdf", "a\\b.pdf",
                            "/etc/notes.pdf", "a:b.pdf", "a*b.pdf", "a?b.pdf", "a<b.pdf",
                            "a>b.pdf", "a|b.pdf", "a\"b.pdf", "a\tb.pdf"}) {
        const FileNameCheck check = checkFileName(bad, folder.path);
        CAPTURE(bad);
        CHECK(check.name.empty());
        CHECK_FALSE(check.error.empty());
    }
}

TEST_CASE("checkFileName refuses a name that already exists")
{
    TempFolder folder;
    folder.write("notes.pdf", "x");

    CHECK_FALSE(checkFileName("notes.pdf", folder.path).error.empty());
    // ".pdf" is appended before the check.
    CHECK_FALSE(checkFileName("notes", folder.path).error.empty());
    CHECK(checkFileName("other", folder.path).name == "other.pdf");

    fs::create_symlink(folder.path / "gone", folder.path / "dangling.pdf");
    CHECK_FALSE(checkFileName("dangling.pdf", folder.path).error.empty());
}

TEST_CASE("PDFs are told apart from other content by their bytes")
{
    const fs::path data = TEST_DATA_DIR;
    CHECK(looksLikePdf(data / "color.pdf"));
    CHECK_FALSE(looksLikePdf(data / "not-a-pdf.pdf"));
    CHECK_FALSE(looksLikeHtml(data / "color.pdf"));

    TempFolder folder;
    CHECK(looksLikePdf(folder.write("junk-first", "\n\n  %PDF-1.7\n")));
    CHECK_FALSE(looksLikePdf(folder.write("late", std::string(1024, 'x') + "%PDF-1.7")));
    CHECK_FALSE(looksLikePdf(folder.write("empty", "")));
    CHECK_FALSE(looksLikePdf(folder.path / "missing"));

    CHECK(looksLikeHtml(folder.write("doctype", "<!DOCTYPE html><title>x</title>")));
    CHECK(looksLikeHtml(folder.write("tag", "\n<HTML lang=en>")));
    CHECK_FALSE(looksLikeHtml(folder.write("slides", "PK\x03\x04 not a page")));
    CHECK_FALSE(looksLikeHtml(folder.path / "missing"));
}
