// M16.1: regression tests for PdfLinks on files made to exhaust the stack, time or memory.
// Found in review 1. test_pdf_links.cpp holds the spec tests.
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>

#include "pdf/PdfLinks.h"

#include <chrono>
#include <cstddef>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <string>
#include <system_error>
#include <vector>

namespace fs = std::filesystem;

namespace {

// Overflowed the 8 MB main stack before the fix, for both kinds of chain.
constexpr int kLongChain = 50000;
constexpr std::size_t kMaxTitleBytes = 4096;
constexpr std::size_t kMaxUriBytes = 8192;

std::string ref(int number)
{
    return std::to_string(number) + " 0 R";
}

// Writes a PDF with two pages: object 3 is page 0 and object 4 is page 1. Tests number their
// objects from 10. The outline starts at object 10.
std::unique_ptr<PdfLinks> openBuilt(std::map<int, std::string> objects,
                                    const std::string& catalogKeys = {},
                                    const std::string& page1Keys = {})
{
    const std::string page = "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 612 792] ";
    objects[1] =
        "<< /Type /Catalog /Pages 2 0 R /Outlines << /First 10 0 R >> " + catalogKeys + " >>";
    objects[2] = "<< /Type /Pages /Kids [3 0 R 4 0 R] /Count 2 >>";
    objects[3] = page + page1Keys + " >>";
    objects[4] = page + ">>";

    std::string out = "%PDF-1.4\n";
    const int size = objects.rbegin()->first + 1;
    std::string xref = "xref\n0 " + std::to_string(size) + "\n0000000000 65535 f \n";
    for (int number = 1; number < size; ++number) {
        const auto it = objects.find(number);
        if (it == objects.end()) {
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

    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const fs::path path = fs::temp_directory_path()
        / ("agentic-reader-test-pdf-links-hostile-" + std::to_string(stamp) + ".pdf");
    std::ofstream(path, std::ios::binary) << out;
    auto links = PdfLinks::open(path, "");
    // poppler keeps the file open. Where that blocks the removal, the file stays behind.
    std::error_code ec;
    fs::remove(path, ec);
    REQUIRE(links != nullptr);
    return links;
}

// Adds a name tree of `levels` levels from object 20 on. Its only leaf maps "x" to page 1.
void addNameTree(std::map<int, std::string>& objects, int levels)
{
    for (int i = 0; i < levels - 1; ++i) {
        objects[20 + i] = "<< /Kids [" + ref(21 + i) + "] >>";
    }
    objects[19 + levels] = "<< /Names [(x) [4 0 R /Fit]] >>";
}

const std::string kTreeKeys = "/Names << /Dests 20 0 R >>";
const std::string kNamedLink =
    "/Annots [<< /Type /Annot /Subtype /Link /Rect [100 100 200 120] /Dest (x) >>]";

std::string titleOf(const std::string& titleObject)
{
    const auto outline = openBuilt({{10, "<< /Title " + titleObject + " >>"}})->outline();
    REQUIRE(outline.size() == 1);
    return outline[0].title;
}

std::string repeat(const std::string& text, int count)
{
    std::string out;
    for (int i = 0; i < count; ++i) {
        out += text;
    }
    return out;
}

} // namespace

TEST_CASE("pdf_links reads an outline action with a very long /Next chain")
{
    std::map<int, std::string> objects;
    objects[10] = "<< /Title (go) /A 20 0 R /Next 11 0 R >>";
    objects[11] = "<< /Title (web) /A << /S /URI /URI (http://a.example/) /Next 20 0 R >> >>";
    for (int i = 0; i < kLongChain; ++i) {
        objects[20 + i] = "<< /S /GoTo /D [4 0 R /Fit]"
            + (i < kLongChain - 1 ? " /Next " + ref(21 + i) : "") + " >>";
    }
    const auto outline = openBuilt(objects)->outline();
    REQUIRE(outline.size() == 2);
    REQUIRE(outline[0].target.has_value());
    CHECK(outline[0].target->page == 1);
    CHECK(outline[1].uri == "http://a.example/");
}

TEST_CASE("pdf_links leaves names unresolved in a very deep name tree")
{
    std::map<int, std::string> objects;
    objects[10] = "<< /Title (named) /Dest (x) /Next 11 0 R >>";
    objects[11] = "<< /Title (explicit) /Dest [4 0 R /Fit] >>";
    addNameTree(objects, kLongChain);

    SUBCASE("links first")
    {
        CHECK(openBuilt(objects, kTreeKeys, kNamedLink)->links(0).empty());
    }
    SUBCASE("outline")
    {
        const auto outline = openBuilt(objects, kTreeKeys)->outline();
        REQUIRE(outline.size() == 2);
        CHECK_FALSE(outline[0].target.has_value());
        CHECK(outline[1].target.has_value());
    }
    SUBCASE("every node is also a child of the root")
    {
        // Looks one level deep when read level by level. poppler goes down first.
        std::string kids;
        for (int i = 1; i < kLongChain; ++i) {
            kids += ref(20 + i) + " ";
        }
        objects[20] = "<< /Kids [" + kids + "] >>";
        CHECK_FALSE(openBuilt(objects, kTreeKeys)->outline().at(0).target.has_value());
    }
    SUBCASE("the old /Dests dictionary still works")
    {
        const auto links = openBuilt(objects, kTreeKeys + " /Dests << /x [4 0 R /Fit] >>");
        CHECK(links->outline().at(0).target.has_value());
    }
}

TEST_CASE("pdf_links resolves names in a tree of up to 64 levels")
{
    for (const int levels : {1, 5, 64, 65}) {
        INFO("levels " << levels);
        std::map<int, std::string> objects{{10, "<< /Title (named) /Dest (x) >>"}};
        addNameTree(objects, levels);
        const auto links = openBuilt(objects, kTreeKeys, kNamedLink);
        CHECK(links->outline().at(0).target.has_value() == (levels <= 64));
        CHECK(links->links(0).size() == (levels <= 64 ? 1u : 0u));
    }
}

TEST_CASE("pdf_links ends on a name tree with a loop or too many nodes")
{
    std::map<int, std::string> objects{{10, "<< /Title (named) /Dest (x) >>"}};
    SUBCASE("loop")
    {
        objects[20] = "<< /Kids [21 0 R] >>";
        objects[21] = "<< /Kids [20 0 R 21 0 R] >>";
    }
    SUBCASE("too many nodes")
    {
        objects[20] = "<< /Kids [21 0 R " + repeat("null ", 100000) + "] >>";
        objects[21] = "<< /Names [(x) [4 0 R /Fit]] >>";
    }
    CHECK_FALSE(openBuilt(objects, kTreeKeys)->outline().at(0).target.has_value());
}

TEST_CASE("pdf_links cuts a long title at 4096 bytes and a character boundary")
{
    CHECK(titleOf("(" + repeat("a", 4096) + ")") == repeat("a", 4096));
    CHECK(titleOf("(" + repeat("a", 4097) + ")") == repeat("a", 4096));
    // No space at the end where the next word does not fit.
    CHECK(titleOf("(" + repeat("a", 4095) + " b)") == repeat("a", 4095));
    // Three bytes each: 1365 fit.
    CHECK(titleOf("<FEFF" + repeat("65E5", 5000) + ">") == repeat("\xE6\x97\xA5", 1365));
    // Surrogate pairs, four bytes each. The odd first letter moves every pair off the cut.
    CHECK(titleOf("<FEFF0061" + repeat("D835DEFC", 9000) + ">")
          == "a" + repeat("\xF0\x9D\x9B\xBC", 1023));
    // Only spaces in between, so the title ends where the file's string is cut, inside a pair.
    CHECK(titleOf("<FEFF0061" + repeat("0020", 8189) + "D835DEFC>") == "a");
}

TEST_CASE("pdf_links reads many entries that share one huge title quickly")
{
    std::map<int, std::string> objects;
    for (int i = 0; i < 1001; ++i) {
        const int number = i == 0 ? 10 : 20 + i;
        objects[number] = "<< /Title 11 0 R" + (i < 1000 ? " /Next " + ref(21 + i) : "") + " >>";
    }
    objects[11] = "(" + std::string(1000000, 'A') + ")";
    const auto links = openBuilt(objects);

    const auto start = std::chrono::steady_clock::now();
    const auto outline = links->outline();
    const std::chrono::duration<double> elapsed = std::chrono::steady_clock::now() - start;
    CHECK(elapsed.count() < 5.0);
    REQUIRE(outline.size() == 1001);
    CHECK(outline.front().title.size() == kMaxTitleBytes);
    CHECK(outline.back().title.size() == kMaxTitleBytes);
}

TEST_CASE("pdf_links keeps an address of 8192 bytes and drops a longer one")
{
    for (const std::size_t length : {kMaxUriBytes, kMaxUriBytes + 1}) {
        INFO("length " << length);
        const bool kept = length <= kMaxUriBytes;
        std::string uri = "http://a.example/";
        uri.append(length - uri.size(), 'x');
        const std::string action = "/A << /S /URI /URI (" + uri + ") >>";
        const auto links = openBuilt({{10, "<< /Title (web) " + action + " >>"}}, {},
                                     "/Annots [<< /Type /Annot /Subtype /Link "
                                     "/Rect [100 100 200 120] " + action + " >>]");

        const auto outline = links->outline();
        REQUIRE(outline.size() == 1);
        CHECK(outline[0].title == "web");
        CHECK_FALSE(outline[0].target.has_value());
        CHECK(outline[0].uri == (kept ? uri : ""));

        const auto pageLinks = links->links(0);
        REQUIRE(pageLinks.size() == (kept ? 1u : 0u));
        if (kept) {
            CHECK(pageLinks[0].uri == uri);
        }
    }
    // poppler puts "http://" in front, and the limit holds for what is returned.
    const std::string www = "www." + std::string(kMaxUriBytes - 4, 'x');
    CHECK(openBuilt({{10, "<< /Title (web) /A << /S /URI /URI (" + www + ") >> >>"}})
              ->outline().at(0).uri.empty());
}

TEST_CASE("pdf_links reads many entries that share one huge address quickly")
{
    const std::string huge = "(http:" + std::string(1000000, 'A') + ")";
    std::map<int, std::string> objects;
    std::string action;
    SUBCASE("the address is shared")
    {
        action = "<< /S /URI /URI 11 0 R >>";
        objects[11] = huge;
    }
    SUBCASE("the action is shared")
    {
        action = "11 0 R";
        objects[11] = "<< /S /URI /URI " + huge + " >>";
    }
    for (int i = 0; i < 1001; ++i) {
        objects[i == 0 ? 10 : 20 + i] = "<< /Title (t) /A " + action
            + (i < 1000 ? " /Next " + ref(21 + i) : "") + " >>";
    }
    const auto links = openBuilt(objects);

    const auto start = std::chrono::steady_clock::now();
    const auto outline = links->outline();
    const std::chrono::duration<double> elapsed = std::chrono::steady_clock::now() - start;
    CHECK(elapsed.count() < 5.0);
    REQUIRE(outline.size() == 1001);
    CHECK(outline.front().uri.empty());
    CHECK(outline.back().uri.empty());
}
