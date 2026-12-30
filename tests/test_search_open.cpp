// M13.4: spec tests for the delayed open of SearchWorker (app/src/pdf/SearchWorker.h).
// The interface is the one test_find.cpp describes. This task does not change it.
//
// Test data (tests/data/, reached through the compile definition TEST_DATA_DIR):
//   sample.pdf  3 pages. "the" has 5 matches without Match case, "zebra" has 1.
//   locked.pdf  sample.pdf encrypted, user password "secret".
//   utf8.pdf    1 page, one line "Café naïve Größe €5", with a classic xref table.
//
// Choices where the spec is silent:
//   - Each test copies its PDF into its own temp directory, because the tests create
//     and delete the file and ctest may run in parallel.
//   - Waits end on the done result, with a 60 s limit, because only a broken worker
//     reaches the limit. The one fixed sleep is the spec's 300 ms.
//   - "Posts only done" is checked when the done result arrives, because done is the
//     last result of a search, so no extra sleep is needed.
//   - Spec 4 ("without opening the file") is checked by deleting the file after the
//     empty query: the next search must find nothing. A worker that had opened the file
//     would still find matches.
//   - Spec 5 and 6 need a slow open. The test writes a PDF with no xref table and many
//     comment lines, because poppler then scans the whole file. It grows the file until
//     PdfDocument::open takes 400 ms, so the test does not depend on the CPU's speed.
//   - "While the file opens" is detected by the file showing up in /proc/self/fd,
//     because the interface reports nothing. So those two tests run on Linux only.
//   - "Never wait" means under half the measured open time. A call that waits for the
//     open takes nearly all of it.
//   - The slow file is deleted during the open, because a replacing search can then find
//     matches only through the document that was being opened.
//   - After a cancel during the open, a second search marks the end of the wait. The
//     worker runs jobs in order, so a leaked result would come before its done result.
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>

#include "pdf/PdfDocument.h"
#include "pdf/SearchWorker.h"

#include <wx/event.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <mutex>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

#ifndef TEST_DATA_DIR
#error "TEST_DATA_DIR must be defined by tests/CMakeLists.txt"
#endif

namespace {

namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;
using std::chrono::milliseconds;

// A directory of its own for each test, removed at the end.
class TempDir
{
public:
    TempDir()
    {
        static std::atomic<int> counter{0};
        const auto stamp = Clock::now().time_since_epoch().count();
        const fs::path dir = fs::temp_directory_path() /
                             ("agentic-reader-search-open-" + std::to_string(stamp) + "-" +
                              std::to_string(counter++));
        fs::create_directories(dir);
        // Canonical, so it compares equal to the links in /proc/self/fd.
        m_path = fs::canonical(dir);
    }
    ~TempDir()
    {
        std::error_code ec;
        fs::remove_all(m_path, ec);
    }
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;

    fs::path operator/(const char* name) const { return m_path / name; }

private:
    fs::path m_path;
};

void copyData(const char* name, const fs::path& to)
{
    fs::copy_file(fs::path(TEST_DATA_DIR) / name, to);
}

// Collects the SearchResults that a SearchWorker queues from its thread.
class CaptureSink : public wxEvtHandler
{
public:
    void QueueEvent(wxEvent* event) override
    {
        const std::unique_ptr<wxEvent> owned(event);
        auto* threadEvent = dynamic_cast<wxThreadEvent*>(event);
        if (!threadEvent || threadEvent->GetEventType() != EVT_SEARCH_RESULT)
            return;
        std::lock_guard lock(m_mutex);
        m_results.push_back(threadEvent->GetPayload<SearchResult>());
        m_cv.notify_all();
    }

    // Waits for the done result of `generation`. False when it does not arrive.
    bool waitDone(unsigned generation)
    {
        std::unique_lock lock(m_mutex);
        return m_cv.wait_for(lock, std::chrono::seconds(60), [&] {
            return std::any_of(m_results.begin(), m_results.end(), [&](const SearchResult& r) {
                return r.done && r.generation == generation;
            });
        });
    }

    std::size_t count()
    {
        std::lock_guard lock(m_mutex);
        return m_results.size();
    }

    std::vector<SearchResult> results()
    {
        std::lock_guard lock(m_mutex);
        return m_results;
    }

private:
    std::mutex m_mutex;
    std::condition_variable m_cv;
    std::vector<SearchResult> m_results;
};

std::vector<SearchResult> resultsOf(CaptureSink& sink, unsigned generation)
{
    std::vector<SearchResult> out;
    for (const SearchResult& r : sink.results())
        if (r.generation == generation)
            out.push_back(r);
    return out;
}

// Runs one search to its done result and returns its results.
std::vector<SearchResult> search(SearchWorker& worker, CaptureSink& sink,
                                 const std::string& query, unsigned generation)
{
    worker.start(query, false, generation);
    REQUIRE_MESSAGE(sink.waitDone(generation), "search for '" << query << "' did not finish");
    return resultsOf(sink, generation);
}

int totalMatches(const std::vector<SearchResult>& results)
{
    int n = 0;
    for (const SearchResult& r : results)
        n += static_cast<int>(r.matches.size());
    return n;
}

void checkOnlyDone(const std::vector<SearchResult>& results)
{
    REQUIRE(results.size() == 1);
    CHECK(results[0].done);
    CHECK(results[0].page == -1);
    CHECK(results[0].matches.empty());
}

} // namespace

// ---------------------------------------------------------------------------
// Spec 1: the first search opens the document

TEST_CASE("search_open opens the file at the first search, not at construction")
{
    const TempDir dir;
    const fs::path file = dir / "late.pdf";
    CaptureSink sink;
    SearchWorker worker(&sink, file);
    std::this_thread::sleep_for(milliseconds(300));
    copyData("sample.pdf", file);

    CHECK(totalMatches(search(worker, sink, "the", 1)) == 5);
}

TEST_CASE("search_open uses the password at the first search")
{
    const TempDir dir;
    const fs::path file = dir / "locked.pdf";
    copyData("locked.pdf", file);
    CaptureSink sink;
    SearchWorker worker(&sink, file, "secret");

    CHECK(totalMatches(search(worker, sink, "the", 1)) == 5);
}

// ---------------------------------------------------------------------------
// Spec 2: the document stays open

// Windows blocks deleting an open file.
#ifndef _WIN32
TEST_CASE("search_open keeps the document open for later searches")
{
    const TempDir dir;
    const fs::path file = dir / "deleted.pdf";
    copyData("sample.pdf", file);
    CaptureSink sink;
    SearchWorker worker(&sink, file);
    CHECK(totalMatches(search(worker, sink, "the", 1)) == 5);

    REQUIRE(fs::remove(file));
    CHECK(totalMatches(search(worker, sink, "zebra", 2)) == 1);
}
#endif

// ---------------------------------------------------------------------------
// Spec 3: a failed open is tried again by the next search

TEST_CASE("search_open retries after a failed open")
{
    const TempDir dir;
    const fs::path file = dir / "missing.pdf";
    CaptureSink sink;
    SearchWorker worker(&sink, file);
    checkOnlyDone(search(worker, sink, "the", 1));
    // Still missing: a second failure is no different.
    checkOnlyDone(search(worker, sink, "the", 2));

    copyData("sample.pdf", file);
    CHECK(totalMatches(search(worker, sink, "the", 3)) == 5);
}

// ---------------------------------------------------------------------------
// Spec 4: an empty query does not open the file

TEST_CASE("search_open finds matches after an empty query on a missing file")
{
    const TempDir dir;
    const fs::path file = dir / "missing.pdf";
    CaptureSink sink;
    SearchWorker worker(&sink, file);
    checkOnlyDone(search(worker, sink, "", 1));

    copyData("sample.pdf", file);
    CHECK(totalMatches(search(worker, sink, "the", 2)) == 5);
}

TEST_CASE("search_open does not open the file for an empty query")
{
    const TempDir dir;
    const fs::path file = dir / "present.pdf";
    copyData("sample.pdf", file);
    CaptureSink sink;
    SearchWorker worker(&sink, file);
    checkOnlyDone(search(worker, sink, "", 1));

    REQUIRE(fs::remove(file));
    checkOnlyDone(search(worker, sink, "the", 2));
}

// ---------------------------------------------------------------------------
// Spec 5 and 6: start() and cancel() while the file opens

#ifdef __linux__
namespace {

// Writes utf8.pdf to `file` with `megabytes` of comment lines in place of its xref
// table, so poppler has to scan the whole file to open it.
void writeSlowPdf(const fs::path& file, int megabytes)
{
    std::ifstream in(fs::path(TEST_DATA_DIR) / "utf8.pdf", std::ios::binary);
    const std::string pdf((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    const std::size_t xref = pdf.find("\nxref\n");
    const std::size_t trailer = pdf.find("\ntrailer\n");
    const std::size_t startxref = pdf.find("\nstartxref\n");
    REQUIRE(xref != std::string::npos);
    REQUIRE(trailer != std::string::npos);
    REQUIRE(startxref != std::string::npos);

    std::string block;
    while (block.size() < 1024 * 1024)
        block += "%\n";

    std::ofstream out(file, std::ios::binary | std::ios::trunc);
    out << pdf.substr(0, xref + 1);
    for (int i = 0; i < megabytes; ++i)
        out << block;
    out << pdf.substr(trailer + 1, startxref - trailer) << "startxref\n0\n%%EOF\n";
    out.close();
    REQUIRE(out.good());
}

// Writes a PDF whose open takes at least 400 ms and returns the time it took.
milliseconds makeSlowPdf(const fs::path& file)
{
    milliseconds took{0};
    for (int megabytes = 32; megabytes <= 256; megabytes *= 2) {
        writeSlowPdf(file, megabytes);
        std::string error;
        const Clock::time_point from = Clock::now();
        const auto doc = PdfDocument::open(file, {}, error);
        took = std::chrono::duration_cast<milliseconds>(Clock::now() - from);
        REQUIRE_MESSAGE(doc != nullptr, error);
        REQUIRE(doc->pageCount() == 1);
        if (took >= milliseconds(400))
            break;
    }
    REQUIRE_MESSAGE(took >= milliseconds(400), "the test PDF opens too fast");
    return took;
}

bool hasFileOpen(const fs::path& file)
{
    std::error_code ec;
    for (fs::directory_iterator it("/proc/self/fd", ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code linkError;
        if (fs::read_symlink(it->path(), linkError) == file)
            return true;
    }
    return false;
}

// Waits until this process has `file` open. False after 60 s.
bool waitFileOpen(const fs::path& file)
{
    const Clock::time_point deadline = Clock::now() + std::chrono::seconds(60);
    while (!hasFileOpen(file)) {
        if (Clock::now() > deadline)
            return false;
        std::this_thread::sleep_for(milliseconds(1));
    }
    return true;
}

} // namespace

TEST_CASE("search_open start during the open returns at once and replaces the search")
{
    const TempDir dir;
    const fs::path file = dir / "slow.pdf";
    const milliseconds openTime = makeSlowPdf(file);
    CaptureSink sink;
    SearchWorker worker(&sink, file);
    worker.start("Caf", false, 1);
    REQUIRE(waitFileOpen(file));

    const Clock::time_point from = Clock::now();
    worker.start("Gr", false, 2);
    CHECK(Clock::now() - from < openTime / 2);
    // Only the document being opened can still give matches.
    REQUIRE(fs::remove(file));

    REQUIRE(sink.waitDone(2));
    CHECK(resultsOf(sink, 1).empty());
    CHECK(totalMatches(resultsOf(sink, 2)) == 1);
}

TEST_CASE("search_open cancel during the open returns at once and posts nothing")
{
    const TempDir dir;
    const fs::path file = dir / "slow.pdf";
    const milliseconds openTime = makeSlowPdf(file);
    CaptureSink sink;
    SearchWorker worker(&sink, file);
    worker.start("Caf", false, 1);
    REQUIRE(waitFileOpen(file));

    const Clock::time_point from = Clock::now();
    worker.cancel();
    CHECK(Clock::now() - from < openTime / 2);
    CHECK(sink.count() == 0);

    CHECK(totalMatches(search(worker, sink, "Gr", 2)) == 1);
    CHECK(resultsOf(sink, 1).empty());
}
#endif
