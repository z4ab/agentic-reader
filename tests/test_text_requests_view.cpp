// M13.2: the implementer's tests, next to test_text_requests.cpp. SelectionLoader
// (app/src/pdf/SelectionLoader.h) decides for PdfView which pages of a selection it asks
// for, and what it does with a result:
//   - spec item 3: no page is asked for twice in one document
//   - spec item 8: nothing of the old selection is left once another document is open
//   - spec item 9: generations, in RenderWorker and for the results of an older document
// and which copy waits (item 5).
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>

#include "pdf/RenderWorker.h"
#include "pdf/Selection.h"
#include "pdf/SelectionLoader.h"
#include "pdf/TextLayer.h"

#include <wx/event.h>

#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <filesystem>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#ifndef TEST_DATA_DIR
#error "TEST_DATA_DIR must be defined by tests/CMakeLists.txt"
#endif

namespace {

constexpr auto kTimeout = std::chrono::seconds(120);

// Collects results, and stops the worker while it queues result number holdAt.
class Sink : public wxEvtHandler
{
public:
    explicit Sink(std::size_t holdAt) : m_holdAt(holdAt) {}

    void QueueEvent(wxEvent* event) override
    {
        const std::unique_ptr<wxEvent> owned(event);
        const auto result = static_cast<wxThreadEvent*>(event)->GetPayload<RenderResult>();
        std::unique_lock lock(m_mutex);
        m_results.emplace_back(result.page, result.generation);
        m_cv.notify_all();
        m_cv.wait_for(lock, kTimeout, [&] { return m_results.size() < m_holdAt; });
    }

    void release()
    {
        std::lock_guard lock(m_mutex);
        m_holdAt = std::numeric_limits<std::size_t>::max();
        m_cv.notify_all();
    }

    // (page, generation) of each result once `count` arrived, or fewer on a timeout.
    std::vector<std::pair<int, unsigned>> waitFor(std::size_t count)
    {
        std::unique_lock lock(m_mutex);
        m_cv.wait_for(lock, kTimeout, [&] { return m_results.size() >= count; });
        return m_results;
    }

private:
    std::mutex m_mutex;
    std::condition_variable m_cv;
    std::size_t m_holdAt;
    std::vector<std::pair<int, unsigned>> m_results;
};

using Results = std::vector<std::pair<int, unsigned>>;
using Pages = std::vector<int>;

const std::filesystem::path kLong = std::filesystem::path(TEST_DATA_DIR) / "long.pdf";

Selection pages(int first, int last)
{
    return {TextPos{first, 0}, TextPos{last, 0}};
}

std::vector<TextBox> boxes(const std::string& text)
{
    TextBox box{};
    box.text = text;
    return {box};
}

} // namespace

// ---------------------------------------------------------------------------
// RenderWorker: generations

TEST_CASE("text_requests a queued page asked again keeps its place and takes the newest generation")
{
    Sink sink(1);
    RenderWorker worker(&sink, kLong);
    worker.requestText({10, 11, 12, 13}, 5);
    REQUIRE(sink.waitFor(1).size() == 1);
    worker.requestText({12}, 7);
    worker.requestText({12, 13}, 3); // older than what is queued: changes nothing
    worker.requestText({99}, 7);
    sink.release();
    CHECK(sink.waitFor(5) == Results{{10, 5}, {11, 5}, {12, 7}, {13, 5}, {99, 7}});
}

TEST_CASE("text_requests the page being read is read again only for a newer generation")
{
    Sink sink(1);
    RenderWorker worker(&sink, kLong);
    worker.requestText({10}, 5);
    REQUIRE(sink.waitFor(1).size() == 1);
    // The worker still has page 10 in hand.
    worker.requestText({10}, 5);
    worker.requestText({10}, 4);
    SUBCASE("same or older")
    {
        worker.requestText({99}, 5);
        sink.release();
        CHECK(sink.waitFor(2) == Results{{10, 5}, {99, 5}});
    }
    SUBCASE("newer")
    {
        worker.requestText({10, 99}, 6);
        sink.release();
        CHECK(sink.waitFor(3) == Results{{10, 5}, {10, 6}, {99, 6}});
    }
}

// ---------------------------------------------------------------------------
// SelectionLoader: which pages are asked for

TEST_CASE("text_requests a growing, shrinking and new selection asks for each page once")
{
    SelectionLoader loader;
    TextLayer layer;
    loader.reset(1);
    layer.setBoxes(0, boxes("a"));
    layer.setBoxes(3, {});
    CHECK(loader.select(pages(0, 4), layer) == Pages{1, 2, 4});
    CHECK(loader.select(pages(0, 6), layer) == Pages{5, 6});
    CHECK(loader.select(pages(0, 2), layer).empty());
    CHECK(loader.select(std::nullopt, layer).empty());
    CHECK(loader.select(pages(0, 7), layer) == Pages{7});
    // Still true once some arrived.
    CHECK(SelectionLoader::store(layer, 1, boxes("b")));
    CHECK(loader.select(pages(0, 8), layer) == Pages{8});
}

TEST_CASE("text_requests another document starts from nothing")
{
    SelectionLoader loader;
    TextLayer layer;
    loader.reset(1);
    CHECK(loader.select(pages(0, 3), layer) == Pages{0, 1, 2, 3});
    CHECK_FALSE(loader.copy(pages(0, 3), layer));

    loader.reset(2);
    layer.clear();
    CHECK(loader.select(std::nullopt, layer).empty());
    // The new document's pages 0 to 3 complete neither the old selection nor its copy.
    for (int page = 0; page <= 3; ++page)
        SelectionLoader::store(layer, page, boxes("new"));
    CHECK_FALSE(loader.finishedSelection(layer));
    CHECK_FALSE(loader.finishedCopy(layer));
    // Its pages can be asked for, although the old document's were.
    layer.clear();
    CHECK(loader.select(pages(1, 2), layer) == Pages{1, 2});
}

TEST_CASE("text_requests results of an older document are refused")
{
    SelectionLoader loader;
    loader.reset(4);
    CHECK(loader.generation() == 4);
    CHECK_FALSE(loader.accepts(3));
    CHECK(loader.accepts(4));
    CHECK(loader.accepts(5)); // after a zoom
}

TEST_CASE("text_requests a page that is loaded keeps its boxes")
{
    TextLayer layer;
    CHECK(SelectionLoader::store(layer, 2, boxes("first")));
    CHECK_FALSE(SelectionLoader::store(layer, 2, {}));
    REQUIRE(layer.boxes(2));
    REQUIRE(layer.boxes(2)->size() == 1);
    CHECK(layer.boxes(2)->front().text == "first");
}

// ---------------------------------------------------------------------------
// SelectionLoader: what finishes when

TEST_CASE("text_requests a selection finishes once, with its last page")
{
    SelectionLoader loader;
    TextLayer layer;
    loader.reset(1);
    loader.select(pages(0, 2), layer);
    SelectionLoader::store(layer, 2, {});
    CHECK_FALSE(loader.finishedSelection(layer));
    SelectionLoader::store(layer, 0, {});
    CHECK_FALSE(loader.finishedSelection(layer));
    SelectionLoader::store(layer, 1, {});
    CHECK(loader.finishedSelection(layer));
    CHECK_FALSE(loader.finishedSelection(layer));
    // Nothing was missing, so nothing finishes.
    loader.select(pages(0, 1), layer);
    CHECK_FALSE(loader.finishedSelection(layer));
}

TEST_CASE("text_requests a waiting copy keeps its selection until its last page or a newer copy")
{
    SelectionLoader loader;
    TextLayer layer;
    loader.reset(1);
    layer.setBoxes(9, boxes("word"));
    loader.select(pages(0, 1), layer);
    CHECK_FALSE(loader.copy(pages(0, 1), layer));
    loader.select(std::nullopt, layer); // the user clicked elsewhere
    SelectionLoader::store(layer, 0, boxes("a"));
    CHECK_FALSE(loader.finishedCopy(layer));

    SUBCASE("last page")
    {
        SelectionLoader::store(layer, 1, boxes("b"));
        const std::optional<Selection> copy = loader.finishedCopy(layer);
        REQUIRE(copy);
        CHECK(copy->text(layer) == "a\nb");
        CHECK_FALSE(loader.finishedCopy(layer));
    }
    SUBCASE("a newer copy that is ready")
    {
        CHECK(loader.copy(pages(9, 9), layer));
        SelectionLoader::store(layer, 1, boxes("b"));
        CHECK_FALSE(loader.finishedCopy(layer));
    }
    SUBCASE("a newer copy that waits too")
    {
        loader.select(pages(1, 2), layer);
        CHECK_FALSE(loader.copy(pages(1, 2), layer));
        SelectionLoader::store(layer, 1, boxes("b"));
        CHECK_FALSE(loader.finishedCopy(layer));
        SelectionLoader::store(layer, 2, boxes("c"));
        const std::optional<Selection> copy = loader.finishedCopy(layer);
        REQUIRE(copy);
        CHECK(copy->start().page == 1);
        CHECK(copy->end().page == 2);
    }
}
