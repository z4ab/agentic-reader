// M13.2: spec tests for the text queue of RenderWorker (app/src/pdf/RenderWorker.h), which
// loads the pages of a long selection in the background. What PdfView, MainFrame and
// ChatPanel do with it is checked in tests/acceptance/m13.2.sh.
//
// Test data: tests/data/long.pdf, 520 pages, page n (1-based) with "Page n of 520" and 25
// lines "Line i of page n. ..." (make_long_pdf.py), about 2 ms per page to extract.
//
// Interface, from the spec:
//
//   void RenderWorker::requestText(std::vector<int> pages, unsigned generation);
//   wxDECLARE_EVENT(EVT_PDF_SELECTION_LOADED, wxCommandEvent);  // pdf/PdfEvents.h
//
// Choices where the spec is silent (the implementer conforms or files a TEST DISPUTE):
//   - A text result carries the page and the generation given to requestText().
//   - The worker holds no lock while it queues an event, as today. The tests stop the
//     worker inside QueueEvent and call it meanwhile. That fixes the order of things
//     without any timing.
//   - Asking again for the page whose text is being read right now is not tested, nor is
//     asking for a queued page with another generation.
//   - ChatPanel::setContextSource takes a std::function<readercontext::Snapshot(bool)>.
//     The flag is true when the source must load the selected pages first: in send() only.
//
// Time limits. "Under 50 ms" and "under 1 s" are the spec's. A busy machine can stop any
// thread for a while, so the best of several tries counts: a call that waits for the pages
// is slow in every try. Everything else waits up to kTimeout and checks order and counts.
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>

#include "chat/ChatPanel.h"
#include "pdf/PdfDocument.h"
#include "pdf/PdfEvents.h"
#include "pdf/RenderWorker.h"

#include <wx/event.h>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <filesystem>
#include <functional>
#include <iterator>
#include <limits>
#include <memory>
#include <mutex>
#include <numeric>
#include <string>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

#ifndef TEST_DATA_DIR
#error "TEST_DATA_DIR must be defined by tests/CMakeLists.txt"
#endif

namespace {

using Clock = std::chrono::steady_clock;

constexpr int kLongPages = 520;
constexpr auto kTimeout = std::chrono::seconds(120);

std::filesystem::path dataFile(const char* name)
{
    return std::filesystem::path(TEST_DATA_DIR) / name;
}

double msSince(Clock::time_point from)
{
    return std::chrono::duration<double, std::milli>(Clock::now() - from).count();
}

std::vector<int> pageRange(int count)
{
    std::vector<int> pages(static_cast<std::size_t>(count));
    std::iota(pages.begin(), pages.end(), 0);
    return pages;
}

// Collects the results a RenderWorker queues from its thread, and can stop the worker
// inside QueueEvent.
class CaptureSink : public wxEvtHandler
{
public:
    void QueueEvent(wxEvent* event) override
    {
        const std::unique_ptr<wxEvent> owned(event);
        auto* threadEvent = dynamic_cast<wxThreadEvent*>(event);
        if (!threadEvent || threadEvent->GetEventType() != EVT_PAGE_RENDERED)
            return;
        std::unique_lock lock(m_mutex);
        m_results.push_back(threadEvent->GetPayload<RenderResult>());
        m_threads.push_back(std::this_thread::get_id());
        m_cv.notify_all();
        m_cv.wait_for(lock, kTimeout, [&] { return m_results.size() < m_holdAt; });
    }

    // The worker stops when it queues result number `count` (1-based), until release().
    void holdAt(std::size_t count)
    {
        std::lock_guard lock(m_mutex);
        m_holdAt = count;
    }

    void release()
    {
        std::lock_guard lock(m_mutex);
        m_holdAt = std::numeric_limits<std::size_t>::max();
        m_cv.notify_all();
    }

    // Waits until `count` results arrived. Returns them, or fewer on a timeout.
    std::vector<RenderResult> waitFor(std::size_t count)
    {
        std::unique_lock lock(m_mutex);
        m_cv.wait_for(lock, kTimeout, [&] { return m_results.size() >= count; });
        return m_results;
    }

    std::vector<std::thread::id> threads()
    {
        std::lock_guard lock(m_mutex);
        return m_threads;
    }

private:
    std::mutex m_mutex;
    std::condition_variable m_cv;
    std::size_t m_holdAt = std::numeric_limits<std::size_t>::max();
    std::vector<RenderResult> m_results;
    std::vector<std::thread::id> m_threads;
};

// Lets the worker go when a test ends early, or its destructor would wait for kTimeout.
class ReleaseAtEnd
{
public:
    explicit ReleaseAtEnd(CaptureSink& sink) : m_sink(sink) {}
    ~ReleaseAtEnd() { m_sink.release(); }

private:
    CaptureSink& m_sink;
};

bool isText(const RenderResult& r)
{
    return !r.image.IsOk() && r.scale == 0 && r.textBoxes.has_value();
}

bool isRender(const RenderResult& r)
{
    return r.image.IsOk() && r.scale > 0;
}

std::vector<int> pagesOf(const std::vector<RenderResult>& results)
{
    std::vector<int> pages;
    for (const RenderResult& r : results)
        pages.push_back(r.page);
    return pages;
}

std::string words(const std::vector<TextBox>& boxes)
{
    std::string out;
    for (const TextBox& b : boxes)
        out += b.text + ' ';
    return out;
}

RenderRequest render(int page, unsigned generation)
{
    return RenderRequest{page, 0.25, generation};
}

} // namespace

// ---------------------------------------------------------------------------
// The interfaces

static_assert(std::is_same_v<decltype(std::declval<RenderWorker&>().requestText(
                                 std::vector<int>{}, 0u)),
                             void>);
static_assert(std::is_same_v<decltype(EVT_PDF_SELECTION_LOADED),
                             decltype(EVT_PDF_SELECTION_CHANGED)>);
static_assert(std::is_invocable_v<decltype(&ChatPanel::setContextSource), ChatPanel&,
                                  std::function<readercontext::Snapshot(bool)>>);

TEST_CASE("text_requests EVT_PDF_SELECTION_LOADED is its own event type")
{
    const wxEventType loaded = EVT_PDF_SELECTION_LOADED;
    CHECK(loaded != wxEVT_NULL);
    CHECK(loaded != EVT_PDF_SELECTION_CHANGED);
}

// ---------------------------------------------------------------------------
// Text results

TEST_CASE("text_requests every page of long.pdf arrives once and in order")
{
    CaptureSink sink;
    RenderWorker worker(&sink, dataFile("long.pdf"));
    worker.requestText(pageRange(kLongPages), 7);
    const std::vector<RenderResult> results = sink.waitFor(kLongPages);
    REQUIRE(pagesOf(results) == pageRange(kLongPages));
    CHECK(std::all_of(results.begin(), results.end(), isText));
    CHECK(std::all_of(results.begin(), results.end(),
                      [](const RenderResult& r) { return r.generation == 7; }));

    std::string error;
    const auto doc = PdfDocument::open(dataFile("long.pdf"), {}, error);
    REQUIRE(doc);
    for (int page : {0, 259, 519}) {
        CAPTURE(page);
        const RenderResult& r = results[static_cast<std::size_t>(page)];
        REQUIRE(r.textBoxes);
        const std::string text = words(*r.textBoxes);
        CHECK(text == words(doc->textBoxes(page)));
        CHECK(text.find("Line 1 of page " + std::to_string(page + 1) + ". ") != std::string::npos);
    }

    // Read on the worker's thread, not in requestText().
    const std::vector<std::thread::id> threads = sink.threads();
    CHECK(std::count(threads.begin(), threads.end(), std::this_thread::get_id()) == 0);

    // Nothing comes twice, and a worker with nothing to do wakes up for a new request. The
    // queue is in order, so page 3 comes after anything left over.
    worker.requestText({3}, 8);
    const std::vector<RenderResult> more = sink.waitFor(kLongPages + 1);
    REQUIRE(more.size() == kLongPages + 1);
    CHECK(isText(more.back()));
    CHECK(more.back().page == 3);
    CHECK(more.back().generation == 8);
}

TEST_CASE("text_requests requestText returns without waiting")
{
    double best = std::numeric_limits<double>::max();
    for (int i = 0; i < 5; ++i) {
        CaptureSink sink;
        RenderWorker worker(&sink, dataFile("long.pdf"));
        const auto start = Clock::now();
        worker.requestText(pageRange(kLongPages), 1);
        best = std::min(best, msSince(start));
    }
    CHECK(best < 50);
}

TEST_CASE("text_requests pages already queued are not added twice")
{
    CaptureSink sink;
    RenderWorker worker(&sink, dataFile("long.pdf"));
    const ReleaseAtEnd releaseAtEnd(sink);
    sink.holdAt(1);
    worker.requestText({10, 11, 12, 12, 13}, 1);
    REQUIRE(sink.waitFor(1).size() == 1);
    // Page 10 is done, 11 to 13 are queued.
    worker.requestText({12, 13, 14, 11}, 1);
    worker.requestText({13, 15}, 1);
    sink.release();
    // Page 99 comes after any page that was added twice.
    worker.requestText({99}, 1);
    CHECK(pagesOf(sink.waitFor(7)) == std::vector<int>{10, 11, 12, 13, 14, 15, 99});
}

// ---------------------------------------------------------------------------
// Renders and text

TEST_CASE("text_requests a render is served before the remaining text pages")
{
    CaptureSink sink;
    RenderWorker worker(&sink, dataFile("long.pdf"));
    const ReleaseAtEnd releaseAtEnd(sink);
    sink.holdAt(3);
    worker.requestText(pageRange(kLongPages), 1);
    REQUIRE(sink.waitFor(3).size() == 3);
    // The worker stands still with 517 text pages queued.
    RenderRequest withText = render(401, 1);
    withText.withText = true;
    worker.setRequests({render(400, 1), withText});
    sink.release();

    const std::vector<RenderResult> results = sink.waitFor(kLongPages + 2);
    REQUIRE(results.size() == kLongPages + 2);
    CHECK(isRender(results[3]));
    CHECK(results[3].page == 400);
    CHECK_FALSE(results[3].textBoxes.has_value());
    CHECK(isRender(results[4]));
    CHECK(results[4].page == 401);
    CHECK(results[4].textBoxes.has_value());

    // The renders neither dropped nor reordered the text pages.
    std::vector<RenderResult> text;
    std::copy_if(results.begin(), results.end(), std::back_inserter(text), isText);
    CHECK(pagesOf(text) == pageRange(kLongPages));
}

TEST_CASE("text_requests setRequests and clear keep the text queue")
{
    CaptureSink sink;
    RenderWorker worker(&sink, dataFile("long.pdf"));
    const ReleaseAtEnd releaseAtEnd(sink);
    sink.holdAt(1);
    worker.requestText(pageRange(20), 1);
    REQUIRE(sink.waitFor(1).size() == 1);

    SUBCASE("clear")
    {
        worker.setRequests({render(400, 1), render(401, 1)});
        worker.clear(); // drops the renders only
    }
    SUBCASE("an empty setRequests")
    {
        worker.setRequests({render(400, 1), render(401, 1)});
        worker.setRequests({});
    }
    worker.requestText({99}, 1);
    sink.release();

    std::vector<int> expected = pageRange(20);
    expected.push_back(99);
    const std::vector<RenderResult> results = sink.waitFor(expected.size());
    CHECK(pagesOf(results) == expected);
    CHECK(std::all_of(results.begin(), results.end(), isText));
}

// ---------------------------------------------------------------------------
// A document that does not open, and the end of the worker

TEST_CASE("text_requests a file that cannot be opened gives empty text for every page")
{
    std::filesystem::path path;
    SUBCASE("missing") { path = dataFile("no-such-file.pdf"); }
    SUBCASE("not a PDF") { path = dataFile("not-a-pdf.pdf"); }
    SUBCASE("password missing") { path = dataFile("locked.pdf"); }

    CaptureSink sink;
    RenderWorker worker(&sink, path);
    worker.requestText({0, 1, 2}, 4);
    const std::vector<RenderResult> results = sink.waitFor(3);
    REQUIRE(pagesOf(results) == std::vector<int>{0, 1, 2});
    for (const RenderResult& r : results) {
        CAPTURE(r.page);
        CHECK(isText(r));
        CHECK(r.generation == 4);
        REQUIRE(r.textBoxes);
        CHECK(r.textBoxes->empty());
    }
}

TEST_CASE("text_requests the destructor does not wait for the queued pages")
{
    double best = std::numeric_limits<double>::max();
    std::size_t fewest = kLongPages;
    for (int i = 0; i < 3; ++i) {
        CaptureSink sink;
        auto worker = std::make_unique<RenderWorker>(&sink, dataFile("long.pdf"));
        worker->requestText(pageRange(kLongPages), 1);
        CHECK(sink.waitFor(1).size() >= 1);
        const auto start = Clock::now();
        worker.reset();
        best = std::min(best, msSince(start));
        fewest = std::min(fewest, sink.waitFor(0).size());
    }
    CHECK(best < 1000);
    CHECK(fewest < kLongPages);
}
