// M16.1: spec tests for PdfLinks (app/src/pdf/PdfLinks.h).
//
// Test data (tests/data/, reached through the compile definition TEST_DATA_DIR):
//   links.pdf      6 pages written by make_links_pdf.py. Its docstring lists the page boxes
//                  and rotations, and its tables say what each outline entry and link is for.
//   sample.pdf     3 pages without outline or links.
//   locked.pdf     sample.pdf with user password "secret" and owner password "ownerpw".
//   not-a-pdf.pdf  plain text.
// Broken and huge files are built by PdfBuilder below in a temporary folder. APP_SRC_DIR is
// app/src, for the check on poppler includes.
//
// Expected coordinates are worked out by hand from the page boxes. For crop [x1 y1 x2 y2]:
//   rotation 0:   x = px - x1, y = y2 - py      rotation 90:  x = py - y1, y = px - x1
//   rotation 180: x = x2 - px, y = py - y1      rotation 270: x = y2 - py, y = x2 - px
//
// Choices where the spec is silent:
//   - Top-level entries are depth 1, so at most 32 levels come back. It is the usual count.
//   - The caps cut the tree and keep the entries read so far (10,000 exactly when the file has
//     more). "Stops at" describes a limit, not a failure. Which entries survive in a nested
//     tree is not checked; in a flat list they are the first ones, in file order.
//   - `open` is true only for a positive /Count, so it is false for a leaf. This is what
//     poppler reports.
//   - An untitled entry with children is kept with the title "", since the spec leaves out only
//     untitled entries without children. poppler reports U+200B for such a title, which must
//     not leak out. A missing /Title or one that is not a string counts as empty.
//   - A target with a page and no usable position is a valid target without `y`. A destination
//     array that is too short, has an unknown view or a page of the wrong type does not resolve.
//   - A top value of 0 is a value: `y` is the clamped page bottom.
//   - An outline entry never has both target and uri, as for links. One entry has one action.
//   - A URI action with an empty or missing string gives no PdfLink, because "exactly one of
//     target and a non-empty uri" cannot hold. The same goes for a link without any action.
//   - A URI starting with "www." comes back with "http://" in front: the spec asks for the text
//     poppler reports, and poppler adds it.
//   - A link whose /Rect does not have 4 numbers is left out: it has no rectangle.
//   - A folder is not a PDF, and a password for a file that needs none is ignored. Both follow
//     PdfDocument::open.
//   - Rotation 270 is tested although item 11 asks only for pages at 90 and 180, because items 5
//     and 7 cover every rotation.
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>

#include "pdf/PdfDocument.h"
#include "pdf/PdfLinks.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <climits>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <regex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#ifndef TEST_DATA_DIR
#error "TEST_DATA_DIR must be defined by tests/CMakeLists.txt"
#endif
#ifndef APP_SRC_DIR
#error "APP_SRC_DIR must be defined by tests/CMakeLists.txt"
#endif

namespace fs = std::filesystem;

namespace {

constexpr double kTolerancePts = 0.5;
constexpr std::size_t kMaxEntries = 10000;
constexpr int kMaxDepth = 32;

fs::path dataFile(const char* name)
{
    return fs::path(TEST_DATA_DIR) / name;
}

std::unique_ptr<PdfLinks> openOk(const fs::path& path, const std::string& password = {})
{
    INFO("file " << path.string());
    auto links = PdfLinks::open(path, password);
    REQUIRE(links != nullptr);
    return links;
}

std::unique_ptr<PdfDocument> openDocument(const fs::path& path)
{
    std::string error;
    auto doc = PdfDocument::open(path, {}, error);
    INFO("open error: " << error);
    REQUIRE(doc != nullptr);
    return doc;
}

bool isNear(double a, double b)
{
    return std::abs(a - b) <= kTolerancePts;
}

class TempDir
{
public:
    TempDir()
    {
        static std::atomic<int> counter{0};
        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        m_path = fs::temp_directory_path()
            / ("agentic-reader-test-pdf-links-" + std::to_string(stamp) + "-"
               + std::to_string(counter++));
        fs::create_directories(m_path);
    }
    ~TempDir()
    {
        std::error_code ec;
        fs::remove_all(m_path, ec);
    }
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;

    const fs::path& path() const { return m_path; }

private:
    fs::path m_path;
};

std::string ref(int number)
{
    return std::to_string(number) + " 0 R";
}

// Writes a PDF with two 612 x 792 pages. Objects 1 to 4 are the catalog, the page tree and the
// two pages. Tests add their own objects from kFirst on, plus extra catalog and page 1 keys.
struct PdfBuilder
{
    static constexpr int kPage1 = 3;
    static constexpr int kFirst = 10;
    // Never written, so a reference to it is dangling.
    static constexpr int kMissing = 9;

    std::map<int, std::string> objects;
    std::string catalogKeys;
    std::string page1Keys;

    fs::path write(const TempDir& dir) const
    {
        std::map<int, std::string> all = objects;
        const std::string page = "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 612 792] ";
        all[1] = "<< /Type /Catalog /Pages 2 0 R " + catalogKeys + " >>";
        all[2] = "<< /Type /Pages /Kids [3 0 R 4 0 R] /Count 2 >>";
        all[3] = page + page1Keys + " >>";
        all[4] = page + ">>";

        std::string out = "%PDF-1.4\n";
        const int size = all.rbegin()->first + 1;
        std::string xref = "xref\n0 " + std::to_string(size) + "\n0000000000 65535 f \n";
        for (int number = 1; number < size; ++number) {
            const auto it = all.find(number);
            if (it == all.end()) {
                xref += "0000000000 65535 f \n";
                continue;
            }
            char line[32];
            std::snprintf(line, sizeof line, "%010d 00000 n \n", static_cast<int>(out.size()));
            xref += line;
            out += std::to_string(number) + " 0 obj\n" + it->second + "\nendobj\n";
        }
        const std::size_t start = out.size();
        out += xref + "trailer\n<< /Size " + std::to_string(size) + " /Root 1 0 R >>\nstartxref\n"
            + std::to_string(start) + "\n%%EOF\n";

        const fs::path path = dir.path() / "built.pdf";
        std::ofstream file(path, std::ios::binary);
        file << out;
        file.close();
        REQUIRE(file.good());
        return path;
    }

    // Points the catalog at an outline whose first entry is `first`.
    void outlineFrom(int first)
    {
        catalogKeys += " /Outlines << /Type /Outlines /First " + ref(first) + " >>";
    }

    // Adds top-level outline entries, one per string of dictionary keys.
    void outlineOf(const std::vector<std::string>& entries)
    {
        outlineFrom(kFirst);
        const int last = kFirst + static_cast<int>(entries.size()) - 1;
        for (int i = kFirst; i <= last; ++i) {
            objects[i] = "<< " + entries[static_cast<std::size_t>(i - kFirst)]
                + (i < last ? " /Next " + ref(i + 1) : "") + " >>";
        }
    }
};

std::string linkAnnot(const std::string& keys, const std::string& rect = "[100 100 200 120]")
{
    return "<< /Type /Annot /Subtype /Link /Rect " + rect + " " + keys + " >>";
}

std::size_t countEntries(const std::vector<OutlineEntry>& entries)
{
    std::size_t count = entries.size();
    for (const OutlineEntry& entry : entries) {
        count += countEntries(entry.children);
    }
    return count;
}

int depthOf(const std::vector<OutlineEntry>& entries)
{
    int depth = 0;
    for (const OutlineEntry& entry : entries) {
        depth = std::max(depth, depthOf(entry.children));
    }
    return entries.empty() ? 0 : depth + 1;
}

struct FlatEntry
{
    int depth;
    const OutlineEntry* entry;
};

void flatten(const std::vector<OutlineEntry>& entries, int depth, std::vector<FlatEntry>& out)
{
    for (const OutlineEntry& entry : entries) {
        out.push_back({depth, &entry});
        flatten(entry.children, depth + 1, out);
    }
}

void checkTarget(const std::optional<PdfTarget>& target, int page, std::optional<double> y)
{
    REQUIRE(target.has_value());
    CHECK(target->page == page);
    REQUIRE(target->y.has_value() == y.has_value());
    if (y) {
        INFO("y " << *target->y << ", expected " << *y);
        CHECK(isNear(*target->y, *y));
    }
}

void checkRect(const RectPts& rect, const RectPts& expected)
{
    INFO("rect " << rect.x << " " << rect.y << " " << rect.w << " " << rect.h << ", expected "
                 << expected.x << " " << expected.y << " " << expected.w << " " << expected.h);
    CHECK(isNear(rect.x, expected.x));
    CHECK(isNear(rect.y, expected.y));
    CHECK(isNear(rect.w, expected.w));
    CHECK(isNear(rect.h, expected.h));
}

struct ExpectedLink
{
    RectPts rect;
    // -1 for a URI link.
    int page;
    std::optional<double> y;
    std::string uri;
};

void checkLinks(const std::vector<PdfLink>& links, const std::vector<ExpectedLink>& expected)
{
    REQUIRE(links.size() == expected.size());
    for (std::size_t i = 0; i < expected.size(); ++i) {
        INFO("link " << i);
        checkRect(links[i].rect, expected[i].rect);
        CHECK(links[i].uri == expected[i].uri);
        if (expected[i].page < 0) {
            CHECK_FALSE(links[i].target.has_value());
        } else {
            checkTarget(links[i].target, expected[i].page, expected[i].y);
        }
    }
}

// Reads the outline of `path`, opening included, and fails when that takes 2 seconds or more.
std::vector<OutlineEntry> outlineInTime(const fs::path& path)
{
    const auto start = std::chrono::steady_clock::now();
    std::vector<OutlineEntry> outline;
    {
        const auto links = openOk(path);
        outline = links->outline();
    }
    const std::chrono::duration<double> elapsed = std::chrono::steady_clock::now() - start;
    CHECK(elapsed.count() < 2.0);
    return outline;
}

std::string readFile(const fs::path& path)
{
    std::ifstream file(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}

} // namespace

// ---- open (item 3) ----

TEST_CASE("pdf_links open fails for a missing file, a folder and files that are not PDFs")
{
    const TempDir dir;
    const fs::path empty = dir.path() / "empty.pdf";
    std::ofstream(empty).close();
    REQUIRE(fs::exists(empty));

    CHECK(PdfLinks::open(dataFile("does-not-exist.pdf"), "") == nullptr);
    CHECK(PdfLinks::open(dir.path(), "") == nullptr);
    CHECK(PdfLinks::open(dataFile("not-a-pdf.pdf"), "") == nullptr);
    CHECK(PdfLinks::open(empty, "") == nullptr);
}

TEST_CASE("pdf_links opens a locked file only with its user or owner password")
{
    CHECK(PdfLinks::open(dataFile("locked.pdf"), "") == nullptr);
    CHECK(PdfLinks::open(dataFile("locked.pdf"), "wrong") == nullptr);
    for (const char* password : {"secret", "ownerpw"}) {
        INFO("password " << password);
        const auto links = openOk(dataFile("locked.pdf"), password);
        CHECK(links->outline().empty());
        CHECK(links->links(0).empty());
    }
}

TEST_CASE("pdf_links ignores a password the file does not need")
{
    CHECK_FALSE(openOk(dataFile("links.pdf"), "secret")->outline().empty());
}

// ---- outline of links.pdf (items 4, 5, 6 and 8) ----

TEST_CASE("pdf_links returns the outline of links.pdf with titles, nesting and targets")
{
    struct Expected
    {
        int depth;
        std::string title;
        bool open;
        // -1 for no target.
        int page;
        std::optional<double> y;
        std::string uri;
    };
    const std::optional<double> noY;
    const std::vector<Expected> expected = {
        {0, "Chapter 1", true, 0, 92.0, ""},
        {1, "Section 1.1", false, 1, 50.0, ""},
        {1, "Section 1.2", false, 1, 300.0, ""},
        {2, "Section 1.2.1", false, 3, 400.0, ""},
        // "Resume" with accents, an en dash, three CJK characters and U+1D6FC, in UTF-8.
        {0,
         "R\xC3\xA9sum\xC3\xA9 \xE2\x80\x93 \xE6\x97\xA5\xE6\x9C\xAC\xE8\xAA\x9E "
         "\xF0\x9D\x9B\xBC",
         false, 3, 150.0, ""},
        {1, "Rotated 90", false, 2, noY, ""},
        {1, "Rotated 270", false, 4, noY, ""},
        {0, "Views", true, -1, noY, ""},
        {1, "Fit", false, 1, noY, ""},
        {1, "FitB", false, 1, noY, ""},
        {1, "FitV", false, 1, noY, ""},
        {1, "FitBV", false, 1, noY, ""},
        {1, "FitBH", false, 1, 250.0, ""},
        {1, "FitH null", false, 1, noY, ""},
        {1, "XYZ null", false, 1, noY, ""},
        {1, "XYZ zero", false, 0, 792.0, ""},
        {1, "Above the crop box", false, 1, 0.0, ""},
        {1, "Below the crop box", false, 1, 600.0, ""},
        {1, "Upside down above", false, 3, 0.0, ""},
        {1, "Upside down below", false, 3, 600.0, ""},
        {0, "No target", false, -1, noY, ""},
        {1, "Missing name", false, -1, noY, ""},
        {1, "Missing name in action", false, -1, noY, ""},
        {1, "Page number too high", false, -1, noY, ""},
        {1, "Page number negative", false, -1, noY, ""},
        {1, "Name to a far page", false, -1, noY, ""},
        {1, "Reference to no page", false, -1, noY, ""},
        {1, "Launch", false, -1, noY, ""},
        {1, "Remote", false, -1, noY, ""},
        {1, "Named", false, -1, noY, ""},
        {1, "Script", false, -1, noY, ""},
        {1, "No action", false, -1, noY, ""},
        {0, "Web site", false, -1, noY, "https://example.com/outline"},
        // Whitespace and control characters collapsed. The page box starts at -100, -50.
        {0, "Messy title here", false, 5, 50.0, ""},
        // Two untitled entries without children are left out here.
        {0, "", false, -1, noY, ""},
        {1, "Child of untitled", false, 5, noY, ""},
    };

    const auto outline = openOk(dataFile("links.pdf"))->outline();
    std::vector<FlatEntry> flat;
    flatten(outline, 0, flat);
    REQUIRE(flat.size() == expected.size());
    for (std::size_t i = 0; i < expected.size(); ++i) {
        const Expected& want = expected[i];
        const OutlineEntry& got = *flat[i].entry;
        INFO("entry " << i << " \"" << want.title << "\"");
        CHECK(flat[i].depth == want.depth);
        CHECK(got.title == want.title);
        CHECK(got.open == want.open);
        CHECK(got.uri == want.uri);
        if (want.page < 0) {
            CHECK_FALSE(got.target.has_value());
        } else {
            checkTarget(got.target, want.page, want.y);
        }
    }
}

// ---- links of links.pdf (items 4 to 7) ----

TEST_CASE("pdf_links returns the links of an upright page in file order")
{
    // Links with a Launch, remote, named or JavaScript action, an unresolvable or missing
    // target, an empty rectangle or a rectangle off the page are not in this list.
    checkLinks(openOk(dataFile("links.pdf"))->links(0),
               {
                   {{72, 212, 200, 20}, 3, 150.0, ""},
                   {{72, 242, 200, 20}, 1, 300.0, ""},
                   {{72, 272, 200, 20}, -1, {}, "http://example.com/plain"},
                   {{72, 302, 200, 20}, -1, {}, "https://example.com/a?b=1&c=2#d"},
                   {{72, 332, 200, 20}, -1, {}, "mailto:reader@example.com?subject=Hi"},
                   {{72, 362, 200, 20}, -1, {}, "file:///etc/hostname"},
                   {{72, 392, 200, 20}, -1, {}, "javascript:alert(1)"},
                   {{300, 272, 200, 20}, -1, {}, "https://example.com/swapped"},
                   {{0, 0, 50, 12}, -1, {}, "https://example.com/corner"},
               });
}

TEST_CASE("pdf_links link rectangles follow the crop box and are clipped to it")
{
    checkLinks(openOk(dataFile("links.pdf"))->links(1),
               {
                   {{50, 70, 80, 30}, -1, {}, "https://example.com/page2"},
                   {{0, 0, 40, 20}, -1, {}, "https://example.com/cut"},
               });
}

TEST_CASE("pdf_links link rectangles follow the page rotation")
{
    const auto links = openOk(dataFile("links.pdf"));
    SUBCASE("90")
    {
        checkLinks(links->links(2), {{{170, 80, 30, 80}, -1, {}, "https://example.com/page3"}});
    }
    SUBCASE("180")
    {
        checkLinks(links->links(3), {{{270, 100, 80, 30}, -1, {}, "https://example.com/page4"}});
    }
    SUBCASE("270")
    {
        checkLinks(links->links(4), {{{400, 240, 30, 80}, 0, 92.0, ""}});
    }
}

TEST_CASE("pdf_links link rectangles use the coordinates of PdfDocument")
{
    const auto doc = openDocument(dataFile("links.pdf"));
    const auto links = openOk(dataFile("links.pdf"));

    // The word "linkbox" is drawn inside the first link of these pages.
    for (int page = 1; page <= 4; ++page) {
        INFO("page " << page);
        const auto pageLinks = links->links(page);
        REQUIRE_FALSE(pageLinks.empty());
        const RectPts rect = pageLinks[0].rect;
        int found = 0;
        for (const TextBox& box : doc->textBoxes(page)) {
            if (box.text != "linkbox") {
                continue;
            }
            ++found;
            const double x = box.bbox.x + box.bbox.w / 2;
            const double y = box.bbox.y + box.bbox.h / 2;
            CHECK(x > rect.x);
            CHECK(x < rect.x + rect.w);
            CHECK(y > rect.y);
            CHECK(y < rect.y + rect.h);
        }
        CHECK(found == 1);
    }

    // Every rectangle lies on its page and every link has exactly one of target and uri.
    for (int page = 0; page < doc->pageCount(); ++page) {
        INFO("page " << page);
        const wxRealPoint size = doc->pageSizePts(page);
        for (const PdfLink& link : links->links(page)) {
            CHECK(link.rect.x >= 0.0);
            CHECK(link.rect.y >= 0.0);
            CHECK(link.rect.w > 0.0);
            CHECK(link.rect.h > 0.0);
            CHECK(link.rect.x + link.rect.w <= size.x + 0.001);
            CHECK(link.rect.y + link.rect.h <= size.y + 0.001);
            CHECK(link.target.has_value() == link.uri.empty());
        }
    }
}

// ---- nothing to return (item 9) ----

TEST_CASE("pdf_links returns empty vectors for a file or page without outline and links")
{
    const auto sample = openOk(dataFile("sample.pdf"));
    CHECK(sample->outline().empty());
    for (int page = 0; page < 3; ++page) {
        CHECK(sample->links(page).empty());
    }
    CHECK(openOk(dataFile("links.pdf"))->links(5).empty());
}

TEST_CASE("pdf_links returns no links for a bad page index")
{
    const auto links = openOk(dataFile("links.pdf"));
    for (const int page : {-1, 6, 1000, INT_MAX, INT_MIN}) {
        INFO("page " << page);
        CHECK(links->links(page).empty());
    }
    // The instance still works afterwards.
    CHECK(links->links(2).size() == 1);
}

TEST_CASE("pdf_links gives the same answer twice and its results outlive it")
{
    auto links = openOk(dataFile("links.pdf"));
    const auto first = links->outline();
    const auto second = links->outline();
    const auto firstLinks = links->links(0);
    const auto secondLinks = links->links(0);
    links.reset();

    CHECK(countEntries(first) == 36);
    CHECK(countEntries(second) == 36);
    REQUIRE(firstLinks.size() == 9);
    REQUIRE(secondLinks.size() == 9);
    CHECK(first[0].children[0].title == "Section 1.1");
    CHECK(firstLinks[2].uri == "http://example.com/plain");
}

// ---- more destinations and URIs (items 4 and 6) ----

TEST_CASE("pdf_links resolves names from the old /Dests dictionary")
{
    const TempDir dir;
    PdfBuilder pdf;
    pdf.catalogKeys = "/Dests << /plain [4 0 R /XYZ 0 700 0] /wrapped << /D [4 0 R /FitH 600] >> >>";
    pdf.outlineOf({
        "/Title (dest) /Dest /plain",
        "/Title (action) /A << /S /GoTo /D /wrapped >>",
        "/Title (missing) /Dest /nowhere",
    });
    pdf.page1Keys = "/Annots [" + linkAnnot("/Dest /plain") + linkAnnot("/Dest /nowhere") + "]";
    const auto links = openOk(pdf.write(dir));

    const auto outline = links->outline();
    REQUIRE(outline.size() == 3);
    checkTarget(outline[0].target, 1, 92.0);
    checkTarget(outline[1].target, 1, 192.0);
    CHECK_FALSE(outline[2].target.has_value());
    checkLinks(links->links(0), {{{100, 672, 100, 20}, 1, 92.0, ""}});
}

TEST_CASE("pdf_links leaves out links with an empty URI and reports poppler's text for www")
{
    const TempDir dir;
    PdfBuilder pdf;
    pdf.page1Keys = "/Annots [" + linkAnnot("/A << /S /URI /URI () >>")
        + linkAnnot("/A << /S /URI >>") + linkAnnot("/A << /S /URI /URI 5 >>")
        + linkAnnot("/A << /S /URI /URI (www.example.com/x) >>") + "]";
    checkLinks(openOk(pdf.write(dir))->links(0),
               {{{100, 672, 100, 20}, -1, {}, "http://www.example.com/x"}});
}

// ---- malformed files ----

TEST_CASE("pdf_links gives no target for malformed outline destinations")
{
    const TempDir dir;
    PdfBuilder pdf;
    const std::vector<std::string> bad = {
        "/Dest 42",
        "/Dest []",
        "/Dest [3 0 R]",
        "/Dest [3 0 R /Bogus 1]",
        "/Dest [(three) /Fit]",
        "/Dest [" + ref(PdfBuilder::kMissing) + " /Fit]",
        "/Dest " + ref(PdfBuilder::kMissing),
        "/A 7",
        "/A << /D [3 0 R /Fit] >>",
        "/A << /S /GoTo >>",
        "/A << /S /Unheard /D [3 0 R /Fit] >>",
    };
    std::vector<std::string> entries;
    for (const std::string& keys : bad) {
        entries.push_back("/Title (bad) " + keys);
    }
    entries.push_back("/Title (good) /Dest [3 0 R /XYZ]");
    pdf.outlineOf(entries);

    const auto outline = openOk(pdf.write(dir))->outline();
    REQUIRE(outline.size() == entries.size());
    for (std::size_t i = 0; i < bad.size(); ++i) {
        INFO("keys " << bad[i]);
        CHECK(outline[i].title == "bad");
        CHECK_FALSE(outline[i].target.has_value());
        CHECK(outline[i].uri.empty());
    }
    checkTarget(outline.back().target, 0, {});
}

TEST_CASE("pdf_links treats a missing or wrong title as empty")
{
    const TempDir dir;
    PdfBuilder pdf;
    pdf.outlineOf({
        "/Dest [3 0 R /Fit]",
        "/Title 5 /Dest [3 0 R /Fit]",
        "/Title () /First 20 0 R /Last 20 0 R /Count 1",
        "/Title (last)",
    });
    pdf.objects[20] = "<< /Title (child) >>";

    const auto outline = openOk(pdf.write(dir))->outline();
    REQUIRE(outline.size() == 2);
    CHECK(outline[0].title.empty());
    CHECK(outline[0].open);
    REQUIRE(outline[0].children.size() == 1);
    CHECK(outline[0].children[0].title == "child");
    CHECK(outline[1].title == "last");
}

TEST_CASE("pdf_links survives an outline that is not an outline")
{
    const TempDir dir;
    for (const std::string& value :
         {std::string("5"), std::string("(text)"), std::string("<< >>"), std::string("<< /First 5 >>"),
          "<< /First " + ref(PdfBuilder::kMissing) + " >>", "<< /First " + ref(9999) + " >>",
          std::string("<< /First 2 0 R /Count -99999 >>"), ref(PdfBuilder::kMissing)}) {
        // /First 2 0 R is the page tree: a dictionary without a title or children.
        INFO("/Outlines " << value);
        PdfBuilder pdf;
        pdf.catalogKeys = "/Outlines " + value;
        CHECK(openOk(pdf.write(dir))->outline().empty());
    }
}

TEST_CASE("pdf_links keeps the entries before a broken /Next and drops a broken /First")
{
    const TempDir dir;
    PdfBuilder pdf;
    pdf.outlineFrom(10);
    pdf.objects[10] = "<< /Title (one) /First " + ref(PdfBuilder::kMissing) + " /Next 11 0 R >>";
    pdf.objects[11] = "<< /Title (two) /First 12 0 R /Next " + ref(PdfBuilder::kMissing) + " >>";
    pdf.objects[12] = "(not a dictionary)";

    const auto outline = openOk(pdf.write(dir))->outline();
    REQUIRE(outline.size() == 2);
    CHECK(outline[0].title == "one");
    CHECK(outline[0].children.empty());
    CHECK(outline[1].title == "two");
    CHECK(outline[1].children.empty());
}

TEST_CASE("pdf_links skips broken annotations and keeps the good ones")
{
    const TempDir dir;
    const std::string action = "/A << /S /URI /URI (https://example.com/good) >>";

    PdfBuilder pdf;
    pdf.page1Keys = "/Annots [5 null " + ref(PdfBuilder::kMissing) + " << >> "
        + linkAnnot(action, "[1 2 3]") + linkAnnot(action, "5")
        + linkAnnot("") + linkAnnot("/A 7") + linkAnnot("/Dest 42") + linkAnnot("/Dest [3 0 R]")
        + linkAnnot("/Dest [" + ref(PdfBuilder::kMissing) + " /Fit]")
        // Another annotation type is not a link.
        + "<< /Type /Annot /Subtype /Text /Rect [10 10 30 30] /Contents (note) " + action + " >>"
        + linkAnnot(action) + "]";
    const auto links = openOk(pdf.write(dir));
    checkLinks(links->links(0), {{{100, 672, 100, 20}, -1, {}, "https://example.com/good"}});
    CHECK(links->links(1).empty());

    PdfBuilder wrongType;
    wrongType.page1Keys = "/Annots 5";
    CHECK(openOk(wrongType.write(dir))->links(0).empty());
}

// ---- limits and cycles (item 8) ----

TEST_CASE("pdf_links ends on an outline whose entries form a cycle")
{
    const TempDir dir;
    PdfBuilder pdf;
    pdf.outlineFrom(10);
    SUBCASE("an entry is its own child and sibling")
    {
        pdf.objects[10] = "<< /Title (first) /First 10 0 R /Next 10 0 R >>";
    }
    SUBCASE("a child points back at its parent")
    {
        pdf.objects[10] = "<< /Title (first) /First 11 0 R >>";
        pdf.objects[11] = "<< /Title (child) /First 10 0 R /Next 10 0 R >>";
    }
    SUBCASE("siblings form a ring")
    {
        pdf.objects[10] = "<< /Title (first) /Next 11 0 R >>";
        pdf.objects[11] = "<< /Title (second) /Next 12 0 R >>";
        pdf.objects[12] = "<< /Title (third) /Next 10 0 R >>";
    }
    SUBCASE("every sibling has the whole list as its children")
    {
        // Refusing an entry only below itself is not enough here: entry k still has the
        // entries before it as children, which makes about 2^60 paths.
        for (int i = 0; i < 60; ++i) {
            pdf.objects[10 + i] = "<< /Title (" + std::string(i == 0 ? "first" : "more")
                + ") /First 10 0 R" + (i < 59 ? " /Next " + ref(11 + i) : "") + " >>";
        }
    }

    const auto outline = outlineInTime(pdf.write(dir));
    REQUIRE_FALSE(outline.empty());
    CHECK(outline[0].title == "first");
    CHECK(countEntries(outline) <= kMaxEntries);
    CHECK(depthOf(outline) <= kMaxDepth);
}

TEST_CASE("pdf_links stops the outline at depth 32")
{
    const TempDir dir;
    PdfBuilder pdf;
    pdf.outlineFrom(10);
    for (int level = 1; level <= 40; ++level) {
        pdf.objects[9 + level] = "<< /Title (Level " + std::to_string(level) + ")"
            + (level < 40 ? " /First " + ref(10 + level) : "") + " >>";
    }
    const auto outline = openOk(pdf.write(dir))->outline();
    CHECK(depthOf(outline) == kMaxDepth);
    CHECK(countEntries(outline) == static_cast<std::size_t>(kMaxDepth));

    std::vector<FlatEntry> flat;
    flatten(outline, 1, flat);
    REQUIRE_FALSE(flat.empty());
    CHECK(flat.back().entry->title == "Level 32");
}

TEST_CASE("pdf_links stops a long flat outline at 10,000 entries")
{
    const TempDir dir;
    PdfBuilder pdf;
    std::vector<std::string> entries;
    for (int i = 1; i <= 10050; ++i) {
        entries.push_back("/Title (E" + std::to_string(i) + ")");
    }
    pdf.outlineOf(entries);
    const auto outline = outlineInTime(pdf.write(dir));
    REQUIRE(outline.size() == kMaxEntries);
    CHECK(outline.front().title == "E1");
    CHECK(outline.back().title == "E10000");
}

TEST_CASE("pdf_links counts the 10,000 entries over the whole tree")
{
    const TempDir dir;
    PdfBuilder pdf;
    pdf.outlineFrom(10);
    // 150 parents with 100 children each: 15,150 entries, no list longer than 150.
    for (int parent = 0; parent < 150; ++parent) {
        const int number = 10 + parent;
        const int firstChild = 1000 + parent * 100;
        pdf.objects[number] = "<< /Title (Parent) /First " + ref(firstChild)
            + (parent < 149 ? " /Next " + ref(number + 1) : "") + " >>";
        for (int child = 0; child < 100; ++child) {
            pdf.objects[firstChild + child] = std::string("<< /Title (Child)")
                + (child < 99 ? " /Next " + ref(firstChild + child + 1) : "") + " >>";
        }
    }
    CHECK(countEntries(outlineInTime(pdf.write(dir))) == kMaxEntries);
}

// ---- side by side with PdfDocument ----

TEST_CASE("pdf_links and PdfDocument work on the same file in either order of destruction")
{
    const fs::path path = dataFile("links.pdf");
    SUBCASE("PdfLinks goes first")
    {
        const auto doc = openDocument(path);
        auto links = openOk(path);
        CHECK(links->links(0).size() == 9);
        CHECK(doc->renderPage(0, 0.5).IsOk());
        links.reset();
        CHECK(doc->renderPage(1, 0.5).IsOk());
        CHECK_FALSE(doc->textBoxes(1).empty());
    }
    SUBCASE("PdfDocument goes first")
    {
        auto doc = openDocument(path);
        const auto links = openOk(path);
        CHECK(doc->renderPage(0, 0.5).IsOk());
        CHECK(links->links(0).size() == 9);
        doc.reset();
        CHECK(links->links(1).size() == 2);
        CHECK(countEntries(links->outline()) == 36);
    }
    SUBCASE("PdfLinks alone, after a PdfDocument came and went")
    {
        openDocument(path).reset();
        CHECK(countEntries(openOk(path)->outline()) == 36);
    }
}

TEST_CASE("pdf_links and PdfDocument work from two threads with one instance each")
{
    const fs::path path = dataFile("links.pdf");
    constexpr int kRounds = 20;

    // Opens and closes an instance per round, so the start and end of poppler's global state
    // overlap too. Threads only count; doctest checks run on the main thread.
    const auto readLinks = [&path](int& good) {
        for (int i = 0; i < kRounds; ++i) {
            const auto links = PdfLinks::open(path, {});
            if (links && countEntries(links->outline()) == 36 && links->links(0).size() == 9) {
                ++good;
            }
        }
    };
    const auto readPages = [&path](int& good) {
        for (int i = 0; i < kRounds; ++i) {
            std::string error;
            const auto doc = PdfDocument::open(path, {}, error);
            if (doc && doc->renderPage(0, 0.5).IsOk() && !doc->textBoxes(1).empty()) {
                ++good;
            }
        }
    };

    int goodA = 0;
    int goodB = 0;
    SUBCASE("a PdfLinks and a PdfDocument")
    {
        std::thread a(readLinks, std::ref(goodA));
        std::thread b(readPages, std::ref(goodB));
        a.join();
        b.join();
    }
    SUBCASE("two PdfLinks")
    {
        std::thread a(readLinks, std::ref(goodA));
        std::thread b(readLinks, std::ref(goodB));
        a.join();
        b.join();
    }
    CHECK(goodA == kRounds);
    CHECK(goodB == kRounds);
}

// ---- where poppler's headers may appear (items 2 and 10) ----

TEST_CASE("pdf_links poppler core headers are included in PdfLinks.cpp only")
{
    const std::regex core(R"re(#\s*include\s*[<"]([^>"]*/)?(PDFDoc|Link|Outline|Annot)\.h[>"])re");
    const std::regex anyInclude(R"re(#\s*include\s*[<"]([^>"]+)[>"])re");
    int files = 0;
    for (const auto& item : fs::recursive_directory_iterator(APP_SRC_DIR)) {
        const std::string extension = item.path().extension().string();
        if (!item.is_regular_file() || (extension != ".h" && extension != ".cpp")) {
            continue;
        }
        ++files;
        INFO("file " << item.path().string());
        CHECK(std::regex_search(readFile(item.path()), core)
              == (item.path().filename() == "PdfLinks.cpp"));
    }
    CHECK(files > 0);

    // PdfLinks.h may include the standard library and the app's own pdf/ headers.
    const std::string header = readFile(fs::path(APP_SRC_DIR) / "pdf" / "PdfLinks.h");
    REQUIRE_FALSE(header.empty());
    for (auto it = std::sregex_iterator(header.begin(), header.end(), anyInclude);
         it != std::sregex_iterator(); ++it) {
        const std::string name = (*it)[1];
        INFO("include " << name);
        CHECK(name.find("poppler") == std::string::npos);
        CHECK((name.rfind("pdf/", 0) == 0 || name.find('.') == std::string::npos));
    }
}
