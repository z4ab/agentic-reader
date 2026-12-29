// M17.3: spec tests for highlightshape (app/src/pdf/HighlightShape.h).
//
// Test data (tests/data/, reached through TEST_DATA_DIR). The box indices of the
// lines are those of tests/test_selection.cpp:
//   sample.pdf   Page 0: heading 0-1, paragraph lines 2-15, 16-26 and 27-28, page
//                number 29. Page 1: heading 0-1, lines 2-15 and 16-18, number 19.
//                Page 2: heading 0-1, line 2-10, number 11.
//   twocol.pdf   Heading 0-2, left column lines 3-8, 9-15, 16-22 and 23-28, right
//                column lines 29-34, 35-41, 42-48 and 49-53.
//
// Interface choices where the spec is silent (the implementer conforms or files
// a TEST DISPUTE):
//   - Both are free functions in namespace highlightshape. HighlightPart and
//     Highlight come from project/Highlights.h.
//   - The rectangle of a line is the smallest one around all its boxes, because
//     that is what "neighbouring boxes join" leaves when heights differ.
//   - Rectangles are in reading order and parts in page order, as in
//     Selection::text().
//   - Box indices outside the page are cut to it, and a range that misses the
//     page gives no part, as in Selection::text().
//   - hit() is tested only well inside and well outside rectangles: the spec does
//     not say whether an edge counts.
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>

#include "pdf/HighlightShape.h"
#include "pdf/PageLayout.h"
#include "pdf/PdfDocument.h"
#include "pdf/Selection.h"
#include "pdf/TextLayer.h"
#include "project/Highlights.h"

#include <algorithm>
#include <cstddef>
#include <filesystem>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#ifndef TEST_DATA_DIR
#error "TEST_DATA_DIR must be defined by tests/CMakeLists.txt"
#endif

namespace {

TextLayer loadPages(const char* name, const std::vector<int>& pages)
{
    std::string error;
    const auto doc = PdfDocument::open(std::filesystem::path(TEST_DATA_DIR) / name, {}, error);
    REQUIRE_MESSAGE(doc != nullptr, "open failed: " << error);
    TextLayer layer;
    for (int page : pages) {
        REQUIRE(page < doc->pageCount());
        layer.setBoxes(page, doc->textBoxes(page));
    }
    return layer;
}

TextBox makeBox(double x, double y, double w, double h, bool spaceAfter = true)
{
    TextBox box;
    box.text = "w";
    box.bbox = RectPts{x, y, w, h};
    box.hasSpaceAfter = spaceAfter;
    return box;
}

Selection select(int fromPage, int fromBox, int toPage, int toBox)
{
    return Selection(TextPos{fromPage, fromBox}, TextPos{toPage, toBox});
}

void checkRect(const RectPts& actual, const RectPts& expected)
{
    CHECK(actual.x == doctest::Approx(expected.x));
    CHECK(actual.y == doctest::Approx(expected.y));
    CHECK(actual.w == doctest::Approx(expected.w));
    CHECK(actual.h == doctest::Approx(expected.h));
}

// The smallest rectangle around boxes first..last of the page.
RectPts around(const TextLayer& layer, int page, int first, int last)
{
    const std::vector<TextBox>* boxes = layer.boxes(page);
    REQUIRE(boxes != nullptr);
    REQUIRE(last < static_cast<int>(boxes->size()));
    const RectPts& start = (*boxes)[static_cast<std::size_t>(first)].bbox;
    double left = start.x;
    double top = start.y;
    double right = start.x + start.w;
    double bottom = start.y + start.h;
    for (int i = first + 1; i <= last; ++i) {
        const RectPts& r = (*boxes)[static_cast<std::size_t>(i)].bbox;
        left = std::min(left, r.x);
        top = std::min(top, r.y);
        right = std::max(right, r.x + r.w);
        bottom = std::max(bottom, r.y + r.h);
    }
    return {left, top, right - left, bottom - top};
}

using Lines = std::vector<std::pair<int, int>>;

// `part` is on `page` and has one rectangle for each range of boxes.
void checkPart(const HighlightPart& part, const TextLayer& layer, int page, const Lines& lines)
{
    CHECK(part.page == page);
    REQUIRE(part.rects.size() == lines.size());
    for (std::size_t i = 0; i < lines.size(); ++i) {
        INFO("page " << page << " line " << i);
        checkRect(part.rects[i], around(layer, page, lines[i].first, lines[i].second));
    }
}

Highlight onPage(int page, std::vector<RectPts> rects)
{
    Highlight h;
    h.parts = {HighlightPart{page, std::move(rects)}};
    return h;
}

} // namespace

TEST_CASE("highlight shape: one word is its box")
{
    const TextLayer layer = loadPages("sample.pdf", {0});
    const auto parts = highlightshape::parts(Selection::word(TextPos{0, 28}), layer);
    REQUIRE(parts.size() == 1);
    checkPart(parts[0], layer, 0, {{28, 28}});
}

TEST_CASE("highlight shape: one line is one rectangle")
{
    const TextLayer layer = loadPages("sample.pdf", {0});
    SUBCASE("the whole line")
    {
        const auto parts =
            highlightshape::parts(Selection::line(layer, TextPos{0, 20}), layer);
        REQUIRE(parts.size() == 1);
        checkPart(parts[0], layer, 0, {{16, 26}});
    }
    SUBCASE("some words of it")
    {
        const auto parts = highlightshape::parts(select(0, 4, 0, 7), layer);
        REQUIRE(parts.size() == 1);
        checkPart(parts[0], layer, 0, {{4, 7}});
    }
}

TEST_CASE("highlight shape: several lines are one rectangle each")
{
    const TextLayer layer = loadPages("sample.pdf", {0});
    const Lines expected{{10, 15}, {16, 26}, {27, 27}};
    SUBCASE("forward")
    {
        const auto parts = highlightshape::parts(select(0, 10, 0, 27), layer);
        REQUIRE(parts.size() == 1);
        checkPart(parts[0], layer, 0, expected);
    }
    SUBCASE("made backwards")
    {
        const auto parts = highlightshape::parts(select(0, 27, 0, 10), layer);
        REQUIRE(parts.size() == 1);
        checkPart(parts[0], layer, 0, expected);
    }
}

TEST_CASE("highlight shape: two columns do not join")
{
    const TextLayer layer = loadPages("twocol.pdf", {0});
    SUBCASE("both columns in full")
    {
        const auto parts = highlightshape::parts(select(0, 3, 0, 53), layer);
        REQUIRE(parts.size() == 1);
        checkPart(parts[0], layer, 0,
                  {{3, 8}, {9, 15}, {16, 22}, {23, 28}, {29, 34}, {35, 41}, {42, 48}, {49, 53}});
        // The left column starts at x = 72 and the right one at x = 324.
        for (std::size_t i = 0; i < 4; ++i) {
            CHECK(parts[0].rects[i].x + parts[0].rects[i].w < 320);
            CHECK(parts[0].rects[i + 4].x > 320);
        }
    }
    SUBCASE("across the column jump")
    {
        const auto parts = highlightshape::parts(select(0, 27, 0, 30), layer);
        REQUIRE(parts.size() == 1);
        checkPart(parts[0], layer, 0, {{27, 28}, {29, 30}});
    }
}

TEST_CASE("highlight shape: two pages give two parts")
{
    const TextLayer layer = loadPages("sample.pdf", {0, 1, 2});
    const auto parts = highlightshape::parts(select(0, 28, 1, 3), layer);
    REQUIRE(parts.size() == 2);
    checkPart(parts[0], layer, 0, {{28, 28}, {29, 29}});
    checkPart(parts[1], layer, 1, {{0, 1}, {2, 3}});
}

TEST_CASE("highlight shape: a page between is taken in full")
{
    const TextLayer layer = loadPages("sample.pdf", {0, 1, 2});
    const auto parts = highlightshape::parts(select(0, 29, 2, 0), layer);
    REQUIRE(parts.size() == 3);
    checkPart(parts[0], layer, 0, {{29, 29}});
    checkPart(parts[1], layer, 1, {{0, 1}, {2, 15}, {16, 18}, {19, 19}});
    checkPart(parts[2], layer, 2, {{0, 0}});
}

TEST_CASE("highlight shape: a page that is not loaded or has no words gives no part")
{
    TextLayer layer = loadPages("sample.pdf", {0, 2});
    SUBCASE("not loaded") {}
    SUBCASE("no words") { layer.setBoxes(1, {}); }

    const auto parts = highlightshape::parts(select(0, 29, 2, 1), layer);
    REQUIRE(parts.size() == 2);
    checkPart(parts[0], layer, 0, {{29, 29}});
    checkPart(parts[1], layer, 2, {{0, 1}});

    CHECK(highlightshape::parts(select(1, 0, 1, 3), layer).empty());
    CHECK(highlightshape::parts(select(1, 0, 1, 3), TextLayer{}).empty());
}

TEST_CASE("highlight shape: indices outside the page are cut to it")
{
    const TextLayer layer = loadPages("sample.pdf", {0});
    const auto parts = highlightshape::parts(select(0, 27, 0, 999), layer);
    REQUIRE(parts.size() == 1);
    checkPart(parts[0], layer, 0, {{27, 28}, {29, 29}});
    CHECK(highlightshape::parts(select(0, 500, 0, 999), layer).empty());
}

TEST_CASE("highlight shape: the rectangle holds words of other heights, with or without a space")
{
    // A word, a footnote mark set higher with no space before it, and a tall word.
    // No baseline is lower than the one before by more than half its height.
    TextLayer layer;
    layer.setBoxes(0, {makeBox(10, 100, 30, 10, false), makeBox(40, 97, 5, 6),
                       makeBox(50, 92, 40, 13), makeBox(10, 120, 20, 10)});
    const auto parts = highlightshape::parts(select(0, 0, 0, 3), layer);
    REQUIRE(parts.size() == 1);
    CHECK(parts[0].page == 0);
    // The third box ends 2 below the second, less than half of 6.
    REQUIRE(parts[0].rects.size() == 2);
    checkRect(parts[0].rects[0], RectPts{10, 92, 80, 18});
    checkRect(parts[0].rects[1], RectPts{10, 120, 20, 10});
}

TEST_CASE("highlight hit: the last highlight under the point wins")
{
    const std::vector<Highlight> list{
        onPage(0, {RectPts{100, 100, 100, 20}}),
        onPage(0, {RectPts{150, 100, 100, 20}}),
        onPage(1, {RectPts{100, 100, 200, 20}}),
    };
    CHECK(highlightshape::hit(list, 0, PointPts{120, 110}) == 0);
    CHECK(highlightshape::hit(list, 0, PointPts{175, 110}) == 1);
    CHECK(highlightshape::hit(list, 0, PointPts{225, 110}) == 1);
    CHECK(highlightshape::hit(list, 1, PointPts{175, 110}) == 2);

    // The order in the list decides, not the position on the page.
    const std::vector<Highlight> swapped{list[1], list[0]};
    CHECK(highlightshape::hit(swapped, 0, PointPts{175, 110}) == 1);
    CHECK(highlightshape::hit(swapped, 0, PointPts{225, 110}) == 0);
}

TEST_CASE("highlight hit: -1 off every rectangle")
{
    const std::vector<Highlight> list{
        onPage(0, {RectPts{100, 100, 100, 10}, RectPts{100, 130, 50, 10}})};
    CHECK(highlightshape::hit({}, 0, PointPts{120, 105}) == -1);
    CHECK(highlightshape::hit(list, 0, PointPts{50, 105}) == -1);
    CHECK(highlightshape::hit(list, 0, PointPts{250, 105}) == -1);
    CHECK(highlightshape::hit(list, 0, PointPts{120, 50}) == -1);
    // Between the two lines, and right of the shorter one.
    CHECK(highlightshape::hit(list, 0, PointPts{120, 120}) == -1);
    CHECK(highlightshape::hit(list, 0, PointPts{180, 135}) == -1);
    CHECK(highlightshape::hit(list, 1, PointPts{120, 105}) == -1);
    CHECK(highlightshape::hit(list, -1, PointPts{120, 105}) == -1);
}

TEST_CASE("highlight hit: every line and page of a highlight counts")
{
    Highlight h = onPage(3, {RectPts{100, 100, 100, 10}, RectPts{100, 130, 50, 10}});
    h.parts.push_back(HighlightPart{4, {RectPts{10, 20, 30, 10}}});
    const std::vector<Highlight> list{h};
    CHECK(highlightshape::hit(list, 3, PointPts{180, 105}) == 0);
    CHECK(highlightshape::hit(list, 3, PointPts{120, 135}) == 0);
    CHECK(highlightshape::hit(list, 4, PointPts{20, 25}) == 0);
    CHECK(highlightshape::hit(list, 4, PointPts{120, 135}) == -1);
}

TEST_CASE("highlight hit: finds what parts made")
{
    const TextLayer layer = loadPages("twocol.pdf", {0});
    Highlight left;
    left.parts = highlightshape::parts(select(0, 3, 0, 28), layer);
    Highlight right;
    right.parts = highlightshape::parts(select(0, 29, 0, 53), layer);
    const std::vector<Highlight> list{left, right};
    const auto centre = [&](int box) {
        const RectPts& r = (*layer.boxes(0))[static_cast<std::size_t>(box)].bbox;
        return PointPts{r.x + r.w / 2, r.y + r.h / 2};
    };
    CHECK(highlightshape::hit(list, 0, centre(1)) == -1);
    CHECK(highlightshape::hit(list, 0, centre(10)) == 0);
    CHECK(highlightshape::hit(list, 0, centre(31)) == 1);
}
