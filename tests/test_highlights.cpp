// M17.3: spec tests for HighlightStore (app/src/project/Highlights.h).
//
// Each case builds a project folder in a fresh temp directory, with copies of
// sample.pdf and twocol.pdf from tests/data (TEST_DATA_DIR). The tests read and
// write .reader/highlights.json directly with nlohmann-json.
//
// Interface choices where the spec is silent (the implementer conforms or files
// a TEST DISPUTE):
//   - HighlightPart, Highlight and HighlightStore are at global scope, like
//     FileState and ChatInfo in Project.h.
//   - forFile(rel) is const and gives something a std::vector<Highlight> can be
//     made from (a value or a const reference): both suit the caller. An unknown
//     `rel` gives an empty list. warnings() is a list of strings, as in Project.
//   - open() never returns nullptr and never throws: it has no `error` to report
//     through, so every problem is a warning.
//   - The order is the order in the file and add() appends, because
//     highlightshape::hit() takes the last one as the topmost.
//   - add() creates .reader/ when it is missing: spec 4 lets the first add
//     create the file, and open() may not create the folder.
//   - add() refuses an `id` that the file already has, a negative page, and a
//     rectangle that is not finite with a positive size: reopening would skip
//     such an entry, so it would be shown but not kept (spec 5). The same `id`
//     under two PDFs is allowed, as spec 7 says "within a file".
//   - setNote() and remove() with an unknown `rel` or `id` return false, set
//     `error` and write nothing, because no change was made. This includes the
//     id of a skipped entry, which the caller never saw.
//   - A corrupt file is moved aside but not replaced by an empty one, unlike
//     project.json, because spec 4 says open() never creates anything.
//   - Two corrupt files within one second get two backups, as in Project,
//     because a backup must not overwrite another.
//   - Removing the last shown highlight of a PDF keeps its key while a skipped
//     entry remains under it: spec 7 (skipped entries stay) protects data, spec
//     8 (the key goes) is tidiness.
//   - A missing "version" reads as 1 and a missing "files" as empty, as in
//     Project.
//   - "files" or "version" of the wrong type: the spec does not say whether the
//     file is moved aside or opened read-only. The tests accept either, but want
//     a warning and want the old bytes to survive a later add().
//   - A PDF whose value under "files" is not an array is skipped with a warning
//     and kept, like a mistyped entry one level down.
//   - A page that is not an integer or does not fit an int is mistyped, because
//     a narrowing cast would show the highlight on another page. A version
//     above 1 is newer even when it does not fit an int.
//   - One bad part or rectangle skips the whole entry: spec 7 says "an entry
//     with", and a partly drawn highlight would look complete.
//   - Text that is not valid UTF-8 (a Linux file name can hold it) may be
//     refused or stored in a repaired form, but must not throw, and what is
//     shown must equal what a reopened store shows.
//   - A failed or finished write leaves no other file in .reader/, as in Project.
//   - Write failures: tests run as root, where permissions do not stop a write.
//     They are made by a non-empty folder in place of highlights.json (the
//     rename fails), a regular file in place of .reader, and on POSIX a file
//     size limit (writing the temporary file fails part way).
//   - The rename is proved by a hard link to the old file: a write in place
//     would change what the link shows.
//   - Not tested, because the spec leaves it open: empty "parts" or "rects".
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>

#include "chat/ChatList.h"
#include "pdf/PageLayout.h"
#include "project/Highlights.h"

#include <nlohmann/json.hpp>

#ifndef _WIN32
#include <csignal>
#include <sys/resource.h>
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#ifndef TEST_DATA_DIR
#error "TEST_DATA_DIR must be defined by tests/CMakeLists.txt"
#endif

namespace fs = std::filesystem;
using nlohmann::json;

namespace {

const std::string kSample = "sample.pdf";
const std::string kTwocol = "papers/twocol.pdf";
// "papers/a<umlaut> <two CJK letters>.pdf" in UTF-8.
const std::string kUtf8Pdf = "papers/\xC3\xA4 \xE8\xAB\x96\xE6\x96\x87.pdf";

fs::path fromUtf8(const std::string& text)
{
    return fs::path(std::u8string(text.begin(), text.end()));
}

void writeFile(const fs::path& path, const std::string& content)
{
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << content;
    out.close();
    REQUIRE(out.good());
}

// UTF-8. On Windows path.string() throws for a name the system code page cannot hold.
std::string nameOf(const fs::path& path)
{
    const std::u8string text = path.u8string();
    return std::string(text.begin(), text.end());
}

std::string readFile(const fs::path& path)
{
    std::ifstream in(path, std::ios::binary);
    REQUIRE_MESSAGE(in.good(), "cannot read " << nameOf(path));
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

// A temp project folder holding three PDFs, removed at scope exit.
class TempProject
{
public:
    explicit TempProject(bool withReaderDir = true, const std::string& suffix = {})
    {
        static std::atomic<int> counter{0};
        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        m_base = fs::temp_directory_path()
            / ("agentic-reader-test-highlights-" + std::to_string(stamp) + "-"
               + std::to_string(counter++));
        m_root = m_base / fromUtf8("project" + suffix);
        fs::create_directories(m_root / "papers");
        if (withReaderDir)
            fs::create_directories(readerDir());

        const fs::path data(TEST_DATA_DIR);
        fs::copy_file(data / "sample.pdf", m_root / kSample);
        fs::copy_file(data / "twocol.pdf", m_root / kTwocol);
        fs::copy_file(data / "sample.pdf", m_root / fromUtf8(kUtf8Pdf));
        for (const fs::path& pdf : pdfPaths()) {
            // An old time, so that any write shows up whatever the clock's step.
            fs::last_write_time(pdf, fs::file_time_type::clock::now() - std::chrono::hours(48));
            m_pdfs[pdf] = {readFile(pdf), fs::last_write_time(pdf)};
        }
    }
    ~TempProject()
    {
        std::error_code ec;
        fs::remove_all(m_base, ec);
    }
    TempProject(const TempProject&) = delete;
    TempProject& operator=(const TempProject&) = delete;

    const fs::path& root() const { return m_root; }
    fs::path readerDir() const { return m_root / ".reader"; }
    fs::path file() const { return readerDir() / "highlights.json"; }
    // Outside the project, so that .reader/ holds only what the store wrote.
    fs::path aside(const std::string& name) const { return m_base / name; }

    // The same PDFs with the same bytes and modification times, and nothing new
    // beside them.
    void checkPdfsUntouched() const
    {
        std::size_t files = 0;
        for (auto it = fs::recursive_directory_iterator(m_root);
             it != fs::recursive_directory_iterator(); ++it) {
            if (it->path() == readerDir()) {
                if (it->is_directory())
                    it.disable_recursion_pending();
                continue;
            }
            if (it->is_regular_file())
                ++files;
        }
        CHECK(files == m_pdfs.size());
        for (const auto& [path, before] : m_pdfs) {
            const std::string name = nameOf(path);
            INFO(name);
            REQUIRE(fs::exists(path));
            const bool sameTime = fs::last_write_time(path) == before.second;
            CHECK(sameTime);
            const bool sameBytes = readFile(path) == before.first;
            CHECK(sameBytes);
        }
    }

private:
    std::vector<fs::path> pdfPaths() const
    {
        return {m_root / kSample, m_root / kTwocol, m_root / fromUtf8(kUtf8Pdf)};
    }

    fs::path m_base;
    fs::path m_root;
    std::map<fs::path, std::pair<std::string, fs::file_time_type>> m_pdfs;
};

std::vector<std::string> namesIn(const fs::path& dir)
{
    std::vector<std::string> names;
    for (const auto& entry : fs::directory_iterator(dir))
        names.push_back(entry.path().filename().string());
    std::sort(names.begin(), names.end());
    return names;
}

std::vector<fs::path> backups(const TempProject& project)
{
    const std::string prefix = "highlights.json.bak-";
    std::vector<fs::path> found;
    for (const std::string& name : namesIn(project.readerDir())) {
        if (name.starts_with(prefix) && name.size() > prefix.size())
            found.push_back(project.readerDir() / name);
    }
    return found;
}

std::unique_ptr<HighlightStore> openStore(const TempProject& project)
{
    std::unique_ptr<HighlightStore> store;
    REQUIRE_NOTHROW(store = HighlightStore::open(project.root()));
    REQUIRE(store != nullptr);
    return store;
}

Highlight makeHighlight(const std::string& id, const std::string& text = "some words",
                        const std::string& note = "")
{
    Highlight h;
    h.id = id;
    h.created = "2026-12-29T10:00:00Z";
    h.text = text;
    h.note = note;
    h.parts = {HighlightPart{0, {RectPts{72.0, 100.25, 200.5, 12.0}}}};
    return h;
}

json entryJson(const std::string& id, const std::string& note = "")
{
    return json{{"id", id},
                {"created", "2026-12-29T10:00:00Z"},
                {"text", "some words"},
                {"note", note},
                {"parts", json::array({json{{"page", 0},
                                            {"rects", json::array({json::array(
                                                          {72.0, 100.25, 200.5, 12.0})})}}})}};
}

json fileJson(json files, int version = 1)
{
    return json{{"version", version}, {"files", std::move(files)}};
}

json readJson(const TempProject& project)
{
    return json::parse(readFile(project.file()));
}

void checkJson(const json& actual, const json& expected)
{
    const std::string actualText = actual.dump(2);
    const std::string expectedText = expected.dump(2);
    CHECK(actualText == expectedText);
}

void checkSame(const std::vector<Highlight>& actual, const std::vector<Highlight>& expected)
{
    REQUIRE(actual.size() == expected.size());
    for (std::size_t i = 0; i < actual.size(); ++i) {
        const Highlight& a = actual[i];
        const Highlight& b = expected[i];
        INFO("highlight " << i << " id " << b.id);
        CHECK(a.id == b.id);
        CHECK(a.created == b.created);
        CHECK(a.text == b.text);
        CHECK(a.note == b.note);
        REQUIRE(a.parts.size() == b.parts.size());
        for (std::size_t p = 0; p < a.parts.size(); ++p) {
            CHECK(a.parts[p].page == b.parts[p].page);
            REQUIRE(a.parts[p].rects.size() == b.parts[p].rects.size());
            for (std::size_t r = 0; r < a.parts[p].rects.size(); ++r) {
                CHECK(a.parts[p].rects[r].x == b.parts[p].rects[r].x);
                CHECK(a.parts[p].rects[r].y == b.parts[p].rects[r].y);
                CHECK(a.parts[p].rects[r].w == b.parts[p].rects[r].w);
                CHECK(a.parts[p].rects[r].h == b.parts[p].rects[r].h);
            }
        }
    }
}

std::vector<Highlight> listOf(const HighlightStore& store, const std::string& rel)
{
    return store.forFile(rel);
}

std::vector<std::string> idsOf(const HighlightStore& store, const std::string& rel)
{
    std::vector<std::string> ids;
    for (const Highlight& h : listOf(store, rel))
        ids.push_back(h.id);
    return ids;
}

using Ids = std::vector<std::string>;

void addOk(HighlightStore& store, const std::string& rel, const Highlight& h)
{
    std::string error;
    const bool ok = store.add(rel, h, error);
    REQUIRE_MESSAGE(ok, "add failed: " << error);
}

void setNoteOk(HighlightStore& store, const std::string& rel, const std::string& id,
               const std::string& note)
{
    std::string error;
    const bool ok = store.setNote(rel, id, note, error);
    REQUIRE_MESSAGE(ok, "setNote failed: " << error);
}

void removeOk(HighlightStore& store, const std::string& rel, const std::string& id)
{
    std::string error;
    const bool ok = store.remove(rel, id, error);
    REQUIRE_MESSAGE(ok, "remove failed: " << error);
}

void addFails(HighlightStore& store, const std::string& rel, const Highlight& h)
{
    std::string error;
    bool ok = true;
    CHECK_NOTHROW(ok = store.add(rel, h, error));
    CHECK_FALSE(ok);
    CHECK_FALSE(error.empty());
}

void setNoteFails(HighlightStore& store, const std::string& rel, const std::string& id)
{
    std::string error;
    bool ok = true;
    CHECK_NOTHROW(ok = store.setNote(rel, id, "never kept", error));
    CHECK_FALSE(ok);
    CHECK_FALSE(error.empty());
}

void removeFails(HighlightStore& store, const std::string& rel, const std::string& id)
{
    std::string error;
    bool ok = true;
    CHECK_NOTHROW(ok = store.remove(rel, id, error));
    CHECK_FALSE(ok);
    CHECK_FALSE(error.empty());
}

// Makes every write of highlights.json fail while it lives: a non-empty folder
// has its name, so nothing can be renamed over it, not even by root.
class BlockedFile
{
public:
    explicit BlockedFile(const TempProject& project)
        : m_file(project.file()), m_saved(project.aside("saved.json")), m_had(fs::exists(m_file))
    {
        if (m_had)
            fs::rename(m_file, m_saved);
        fs::create_directories(m_file / "in-the-way");
    }
    ~BlockedFile()
    {
        std::error_code ec;
        fs::remove_all(m_file, ec);
        if (m_had)
            fs::rename(m_saved, m_file, ec);
    }
    BlockedFile(const BlockedFile&) = delete;
    BlockedFile& operator=(const BlockedFile&) = delete;

private:
    fs::path m_file;
    fs::path m_saved;
    bool m_had;
};

#ifndef _WIN32
// Limits files this process writes to a few bytes while it lives. It holds for
// root too. Only the call under test may run inside it.
class FileSizeLimit
{
public:
    FileSizeLimit()
    {
        m_oldHandler = std::signal(SIGXFSZ, SIG_IGN);
        m_set = getrlimit(RLIMIT_FSIZE, &m_old) == 0;
        rlimit limited = m_old;
        limited.rlim_cur = 10;
        m_set = m_set && setrlimit(RLIMIT_FSIZE, &limited) == 0;
    }
    ~FileSizeLimit()
    {
        if (m_set)
            setrlimit(RLIMIT_FSIZE, &m_old);
        std::signal(SIGXFSZ, m_oldHandler);
    }
    FileSizeLimit(const FileSizeLimit&) = delete;
    FileSizeLimit& operator=(const FileSizeLimit&) = delete;

    bool isSet() const { return m_set; }

private:
    rlimit m_old{};
    void (*m_oldHandler)(int) = SIG_DFL;
    bool m_set = false;
};
#endif

} // namespace

// Items 1 to 3: the data, the operations and the file format.

TEST_CASE("highlights: add, note, remove and reopen round-trip")
{
    TempProject project;
    Highlight first = makeHighlight(chatlist::newChatId(), "The quick brown fox");
    first.created = chatlist::utcNow();
    first.parts = {HighlightPart{0, {RectPts{72.125, 100.1, 0.1 + 0.2, 10.175},
                                     RectPts{72, 114, 133.7, 10.175}}},
                   HighlightPart{2, {RectPts{0, 0, 612, 1.0 / 3.0}}}};
    Highlight second = makeHighlight(chatlist::newChatId(), "zebra.", "a note from the start");
    const Highlight other = makeHighlight(chatlist::newChatId(), "Bravo");
    REQUIRE(first.id != second.id);

    {
        auto store = openStore(project);
        addOk(*store, kSample, first);
        addOk(*store, kSample, second);
        addOk(*store, kTwocol, other);
        checkSame(listOf(*store, kSample), {first, second});
        checkSame(listOf(*store, kTwocol), {other});
        CHECK(listOf(*store, "not-there.pdf").empty());
    }
    {
        auto store = openStore(project);
        CHECK(store->warnings().empty());
        CHECK_FALSE(store->readOnly());
        checkSame(listOf(*store, kSample), {first, second});
        checkSame(listOf(*store, kTwocol), {other});

        setNoteOk(*store, kSample, first.id, "remember this");
        first.note = "remember this";
        checkSame(listOf(*store, kSample), {first, second});
    }
    {
        auto store = openStore(project);
        checkSame(listOf(*store, kSample), {first, second});
        setNoteOk(*store, kSample, second.id, "");
        second.note.clear();
        removeOk(*store, kSample, first.id);
        checkSame(listOf(*store, kSample), {second});
    }
    auto store = openStore(project);
    CHECK(store->warnings().empty());
    checkSame(listOf(*store, kSample), {second});
    checkSame(listOf(*store, kTwocol), {other});
    project.checkPdfsUntouched();
}

TEST_CASE("highlights: the file has the format of the spec")
{
    TempProject project;
    auto store = openStore(project);
    Highlight h = makeHighlight("0b7e4c1e-0000-4000-8000-000000000001", "two lines", "why");
    h.parts = {HighlightPart{1, {RectPts{72, 100.5, 200, 12}, RectPts{72, 114.5, 90.25, 12}}},
               HighlightPart{2, {RectPts{70, 80, 10, 11}}}};
    addOk(*store, kTwocol, h);

    const json j = readJson(project);
    REQUIRE(j.is_object());
    CHECK(j.size() == 2);
    REQUIRE(j.contains("version"));
    CHECK(j["version"].is_number_integer());
    CHECK(j["version"].get<int>() == 1);
    REQUIRE(j.contains("files"));
    REQUIRE(j["files"].is_object());
    CHECK(j["files"].size() == 1);
    REQUIRE(j["files"].contains(kTwocol));
    const json& list = j["files"][kTwocol];
    REQUIRE(list.is_array());
    REQUIRE(list.size() == 1);
    CHECK(list[0].size() == 5);
    CHECK(list[0].at("id").get<std::string>() == h.id);
    CHECK(list[0].at("created").get<std::string>() == h.created);
    CHECK(list[0].at("text").get<std::string>() == "two lines");
    CHECK(list[0].at("note").get<std::string>() == "why");
    const json& parts = list[0].at("parts");
    REQUIRE(parts.is_array());
    REQUIRE(parts.size() == 2);
    CHECK(parts[0].size() == 2);
    CHECK(parts[0].at("page").get<int>() == 1);
    CHECK(parts[1].at("page").get<int>() == 2);
    using Rects = std::vector<std::vector<double>>;
    CHECK((parts[0].at("rects").get<Rects>()
           == Rects{{72, 100.5, 200, 12}, {72, 114.5, 90.25, 12}}));
    CHECK((parts[1].at("rects").get<Rects>() == Rects{{70, 80, 10, 11}}));
}

TEST_CASE("highlights: a file written by hand in the spec's format is read")
{
    TempProject project;
    writeFile(project.file(), R"({"version": 1, "files": {"papers/twocol.pdf": [
        {"id": "a", "created": "2026-01-02T03:04:05Z", "text": "t", "note": "n",
         "parts": [{"page": 3, "rects": [[-2, 0, 3, 4.5]]}]}]}})");
    auto store = openStore(project);
    CHECK(store->warnings().empty());
    CHECK_FALSE(store->readOnly());
    Highlight expected;
    expected.id = "a";
    expected.created = "2026-01-02T03:04:05Z";
    expected.text = "t";
    expected.note = "n";
    expected.parts = {HighlightPart{3, {RectPts{-2, 0, 3, 4.5}}}};
    checkSame(listOf(*store, kTwocol), {expected});
}

TEST_CASE("highlights: UTF-8 text, notes with line breaks and non-ASCII file names")
{
    TempProject project(true, " \xC3\xB1\xE2\x82\xAC");
    // Accents, an fi ligature, CJK, an emoji outside the BMP, and what JSON escapes.
    const std::string text = "na\xC3\xAFve \xEF\xAC\x81rst \xE8\xAB\x96\xE6\x96\x87";
    const std::string note = "line one\nline two\r\n\n\ttab \"quoted\" back\\slash \xF0\x9F\x93\x96\n";
    const Highlight h = makeHighlight("u1", text, note);
    {
        auto store = openStore(project);
        addOk(*store, kUtf8Pdf, h);
        checkSame(listOf(*store, kUtf8Pdf), {h});
    }
    {
        const json j = readJson(project);
        REQUIRE(j.at("files").contains(kUtf8Pdf));
        CHECK(j["files"][kUtf8Pdf].at(0).at("note").get<std::string>() == note);
    }
    auto store = openStore(project);
    CHECK(store->warnings().empty());
    checkSame(listOf(*store, kUtf8Pdf), {h});

    const std::string newNote = "\xE4\xB8\x80\n\xE4\xBA\x8C";
    setNoteOk(*store, kUtf8Pdf, "u1", newNote);
    CHECK(listOf(*openStore(project), kUtf8Pdf).at(0).note == newNote);
    removeOk(*store, kUtf8Pdf, "u1");
    CHECK(listOf(*openStore(project), kUtf8Pdf).empty());
    project.checkPdfsUntouched();
}

TEST_CASE("highlights: bytes that are not UTF-8 do not throw or show what is not kept")
{
    TempProject project;
    auto store = openStore(project);
    const Highlight good = makeHighlight("good");
    addOk(*store, kSample, good);

    const std::string bad = "broken \xFF\xC3 text";
    std::string rel = kSample;
    std::string error;
    bool ok = false;
    SUBCASE("in the text")
    {
        REQUIRE_NOTHROW(ok = store->add(rel, makeHighlight("bad", bad), error));
    }
    SUBCASE("in the note of add")
    {
        REQUIRE_NOTHROW(ok = store->add(rel, makeHighlight("bad", "t", bad), error));
    }
    SUBCASE("in setNote")
    {
        REQUIRE_NOTHROW(ok = store->setNote(rel, "good", bad, error));
    }
    SUBCASE("in the file name")
    {
        rel = "papers/\xFF.pdf";
        REQUIRE_NOTHROW(ok = store->add(rel, makeHighlight("bad"), error));
    }
    if (!ok)
        CHECK_FALSE(error.empty());
    auto reopened = openStore(project);
    CHECK(reopened->warnings().empty());
    checkSame(listOf(*reopened, kSample), listOf(*store, kSample));
    checkSame(listOf(*reopened, rel), listOf(*store, rel));

    // The store still works.
    addOk(*store, kTwocol, makeHighlight("later"));
    CHECK(idsOf(*openStore(project), kTwocol) == Ids{"later"});
}

TEST_CASE("highlights: note and remove of an unknown highlight fail and write nothing")
{
    TempProject project;
    auto store = openStore(project);
    setNoteFails(*store, kSample, "a");
    removeFails(*store, kSample, "a");
    CHECK_FALSE(fs::exists(project.file()));

    const Highlight a = makeHighlight("a");
    addOk(*store, kSample, a);
    const std::string before = readFile(project.file());
    setNoteFails(*store, kSample, "b");
    removeFails(*store, kSample, "b");
    // The id exists, but under another PDF.
    setNoteFails(*store, kTwocol, "a");
    removeFails(*store, kTwocol, "a");
    CHECK(readFile(project.file()) == before);
    checkSame(listOf(*store, kSample), {a});
    CHECK(listOf(*store, kTwocol).empty());
}

TEST_CASE("highlights: add refuses what a reopened store would skip")
{
    TempProject project;
    auto store = openStore(project);
    const Highlight a = makeHighlight("a");
    addOk(*store, kSample, a);
    const std::string before = readFile(project.file());

    Highlight bad = makeHighlight("b");
    SUBCASE("an id the PDF already has") { bad.id = "a"; }
    SUBCASE("a negative page") { bad.parts[0].page = -1; }
    SUBCASE("no width") { bad.parts[0].rects[0].w = 0; }
    SUBCASE("a negative height") { bad.parts[0].rects[0].h = -1; }
    SUBCASE("not a number")
    {
        bad.parts[0].rects[0].x = std::numeric_limits<double>::quiet_NaN();
    }
    SUBCASE("infinite")
    {
        bad.parts[0].rects[0].w = std::numeric_limits<double>::infinity();
    }
    addFails(*store, kSample, bad);
    checkSame(listOf(*store, kSample), {a});
    CHECK(readFile(project.file()) == before);
}

TEST_CASE("highlights: two PDFs may hold the same id")
{
    TempProject project;
    auto store = openStore(project);
    addOk(*store, kSample, makeHighlight("same"));
    addOk(*store, kTwocol, makeHighlight("same"));
    setNoteOk(*store, kTwocol, "same", "only here");

    auto reopened = openStore(project);
    CHECK(reopened->warnings().empty());
    REQUIRE(idsOf(*reopened, kSample) == Ids{"same"});
    REQUIRE(idsOf(*reopened, kTwocol) == Ids{"same"});
    CHECK(listOf(*reopened, kSample)[0].note.empty());
    CHECK(listOf(*reopened, kTwocol)[0].note == "only here");
    removeOk(*reopened, kSample, "same");
    CHECK(idsOf(*reopened, kTwocol) == Ids{"same"});
}

// Item 4: a missing file.

TEST_CASE("highlights: open creates nothing and the first add creates the file")
{
    bool withReaderDir = true;
    SUBCASE("with .reader") { withReaderDir = true; }
    SUBCASE("without .reader") { withReaderDir = false; }
    TempProject project(withReaderDir);

    auto store = openStore(project);
    CHECK(store->warnings().empty());
    CHECK_FALSE(store->readOnly());
    CHECK(listOf(*store, kSample).empty());
    CHECK(fs::exists(project.readerDir()) == withReaderDir);
    CHECK_FALSE(fs::exists(project.file()));

    addOk(*store, kSample, makeHighlight("a"));
    CHECK(namesIn(project.readerDir()) == Ids{"highlights.json"});
    CHECK(idsOf(*openStore(project), kSample) == Ids{"a"});
    project.checkPdfsUntouched();
}

TEST_CASE("highlights: open does not rewrite a good file")
{
    TempProject project;
    // Compact, so that a rewrite would change the bytes.
    const std::string text = fileJson({{kSample, json::array({entryJson("a")})}}).dump();
    writeFile(project.file(), text);
    auto store = openStore(project);
    CHECK(idsOf(*store, kSample) == Ids{"a"});
    CHECK(readFile(project.file()) == text);
    CHECK(namesIn(project.readerDir()) == Ids{"highlights.json"});
}

// Item 5: every change is written at once and undone when the write fails.

TEST_CASE("highlights: every change is on disk when the call returns")
{
    TempProject project;
    auto store = openStore(project);
    addOk(*store, kSample, makeHighlight("a"));
    CHECK(idsOf(*openStore(project), kSample) == Ids{"a"});
    addOk(*store, kSample, makeHighlight("b"));
    CHECK(idsOf(*openStore(project), kSample) == Ids{"a", "b"});
    setNoteOk(*store, kSample, "b", "note");
    CHECK(listOf(*openStore(project), kSample).at(1).note == "note");
    removeOk(*store, kSample, "a");
    CHECK(idsOf(*openStore(project), kSample) == Ids{"b"});
    CHECK(namesIn(project.readerDir()) == Ids{"highlights.json"});
}

TEST_CASE("highlights: the file is replaced by a rename, not written in place")
{
    TempProject project;
    auto store = openStore(project);
    addOk(*store, kSample, makeHighlight("a"));

    const auto replacesFile = [&](const char* name, auto change) {
        INFO(name);
        const fs::path link = project.aside(std::string("link-") + name);
        fs::create_hard_link(project.file(), link);
        const std::string before = readFile(link);
        change();
        CHECK(readFile(link) == before);
        CHECK(readFile(project.file()) != before);
        CHECK(namesIn(project.readerDir()) == Ids{"highlights.json"});
    };
    replacesFile("add", [&] { addOk(*store, kSample, makeHighlight("b")); });
    replacesFile("note", [&] { setNoteOk(*store, kSample, "a", "x"); });
    replacesFile("remove", [&] { removeOk(*store, kSample, "a"); });
}

TEST_CASE("highlights: a failed write undoes the change in memory")
{
    TempProject project;
    auto store = openStore(project);
    const Highlight a = makeHighlight("a", "first", "old note");
    const Highlight b = makeHighlight("b", "second");
    const Highlight c = makeHighlight("c", "third");
    addOk(*store, kSample, a);
    addOk(*store, kSample, b);
    addOk(*store, kSample, c);
    const std::string before = readFile(project.file());
    {
        const BlockedFile blocked(project);
        addFails(*store, kSample, makeHighlight("d"));
        checkSame(listOf(*store, kSample), {a, b, c});
        addFails(*store, kTwocol, makeHighlight("d"));
        CHECK(listOf(*store, kTwocol).empty());
        setNoteFails(*store, kSample, "a");
        checkSame(listOf(*store, kSample), {a, b, c});
        // From the middle, so that the undo must keep the order.
        removeFails(*store, kSample, "b");
        checkSame(listOf(*store, kSample), {a, b, c});
        CHECK(namesIn(project.readerDir()) == Ids{"highlights.json"});
        project.checkPdfsUntouched();
    }
    REQUIRE(readFile(project.file()) == before);

    // The next change works and saves none of the failed ones.
    setNoteOk(*store, kSample, "c", "works again");
    Highlight changed = c;
    changed.note = "works again";
    checkSame(listOf(*store, kSample), {a, b, changed});
    checkSame(listOf(*openStore(project), kSample), {a, b, changed});
    CHECK(readJson(project).at("files").size() == 1);

    // A failed add can be repeated with the same id.
    addOk(*store, kSample, makeHighlight("d"));
    CHECK(idsOf(*openStore(project), kSample) == Ids{"a", "b", "c", "d"});
}

TEST_CASE("highlights: a failed remove of the last highlight keeps it")
{
    TempProject project;
    auto store = openStore(project);
    const Highlight a = makeHighlight("a");
    addOk(*store, kSample, a);
    {
        const BlockedFile blocked(project);
        removeFails(*store, kSample, "a");
        checkSame(listOf(*store, kSample), {a});
    }
    addOk(*store, kTwocol, makeHighlight("b"));
    checkSame(listOf(*openStore(project), kSample), {a});
}

TEST_CASE("highlights: add fails when .reader cannot be a folder")
{
    TempProject project(false);
    writeFile(project.readerDir(), "a file in the way");
    auto store = openStore(project);
    CHECK(listOf(*store, kSample).empty());
    addFails(*store, kSample, makeHighlight("a"));
    CHECK(listOf(*store, kSample).empty());
    CHECK(readFile(project.readerDir()) == "a file in the way");
    project.checkPdfsUntouched();
}

#ifndef _WIN32
TEST_CASE("highlights: a write that stops part way leaves the old file whole")
{
    TempProject project;
    auto store = openStore(project);
    bool limited = false;
    bool ok = true;
    std::string error;

    // The first add of all.
    {
        const FileSizeLimit limit;
        limited = limit.isSet();
        ok = store->add(kSample, makeHighlight("a"), error);
    }
    REQUIRE(limited);
    CHECK_FALSE(ok);
    CHECK_FALSE(error.empty());
    CHECK(listOf(*store, kSample).empty());
    CHECK(namesIn(project.readerDir()).empty());

    const Highlight a = makeHighlight("a");
    addOk(*store, kSample, a);
    const std::string before = readFile(project.file());
    SUBCASE("add")
    {
        const FileSizeLimit limit;
        ok = store->add(kSample, makeHighlight("b"), error = "");
    }
    SUBCASE("note")
    {
        const FileSizeLimit limit;
        ok = store->setNote(kSample, "a", "lost", error = "");
    }
    SUBCASE("remove")
    {
        const FileSizeLimit limit;
        ok = store->remove(kSample, "a", error = "");
    }
    CHECK_FALSE(ok);
    CHECK_FALSE(error.empty());
    checkSame(listOf(*store, kSample), {a});
    CHECK(readFile(project.file()) == before);
    CHECK(namesIn(project.readerDir()) == Ids{"highlights.json"});
    project.checkPdfsUntouched();
}
#endif

// Item 6: corrupt files and newer versions.

TEST_CASE("highlights: a corrupt file is moved to a backup with a warning")
{
    std::string content;
    SUBCASE("not JSON") { content = "this is { not json"; }
    SUBCASE("binary") { content = std::string("\x00\xFF\xFE\x01", 4); }
    SUBCASE("empty file") { content = ""; }
    SUBCASE("truncated")
    {
        const std::string whole = fileJson({{kSample, json::array({entryJson("a")})}}).dump(2);
        content = whole.substr(0, whole.size() / 2);
    }
    SUBCASE("text after the object") { content = R"({"version": 1, "files": {}} {)"; }
    SUBCASE("an array") { content = "[1, 2]"; }
    SUBCASE("null") { content = "null"; }
    SUBCASE("a string") { content = "\"files\""; }

    TempProject project;
    writeFile(project.file(), content);
    auto store = openStore(project);
    CHECK_FALSE(store->warnings().empty());
    CHECK_FALSE(store->readOnly());
    CHECK(listOf(*store, kSample).empty());
    CHECK_FALSE(fs::exists(project.file()));
    REQUIRE(backups(project).size() == 1);
    CHECK((readFile(backups(project)[0]) == content));
    CHECK(namesIn(project.readerDir()).size() == 1);

    // The store works on, and the backup stays.
    addOk(*store, kSample, makeHighlight("new"));
    auto reopened = openStore(project);
    CHECK(reopened->warnings().empty());
    CHECK(idsOf(*reopened, kSample) == Ids{"new"});
    REQUIRE(backups(project).size() == 1);
    CHECK((readFile(backups(project)[0]) == content));
    project.checkPdfsUntouched();
}

TEST_CASE("highlights: a second corrupt file does not overwrite the first backup")
{
    TempProject project;
    for (const std::string content : {"broken one", "broken two", "broken three"}) {
        writeFile(project.file(), content);
        openStore(project);
    }
    std::vector<std::string> contents;
    for (const fs::path& backup : backups(project))
        contents.push_back(readFile(backup));
    std::sort(contents.begin(), contents.end());
    CHECK(contents == Ids{"broken one", "broken three", "broken two"});
}

TEST_CASE("highlights: a newer version opens read-only and shows what it can read")
{
    json unreadable = entryJson("odd");
    unreadable["parts"] = "a new format";
    json known = entryJson("known", "kept");
    known["colour"] = "green";
    json j = fileJson({{kSample, json::array({known, unreadable})}}, 2);
    SUBCASE("version 2") {}
    SUBCASE("a version that does not fit an int") { j["version"] = 4294967297LL; }

    TempProject project;
    const std::string text = j.dump();
    writeFile(project.file(), text);
    auto store = openStore(project);
    CHECK(store->readOnly());
    CHECK_FALSE(store->warnings().empty());
    checkSame(listOf(*store, kSample), {makeHighlight("known", "some words", "kept")});

    addFails(*store, kSample, makeHighlight("b"));
    addFails(*store, kTwocol, makeHighlight("b"));
    setNoteFails(*store, kSample, "known");
    removeFails(*store, kSample, "known");
    checkSame(listOf(*store, kSample), {makeHighlight("known", "some words", "kept")});
    CHECK(listOf(*store, kTwocol).empty());
    CHECK(readFile(project.file()) == text);
    CHECK(namesIn(project.readerDir()) == Ids{"highlights.json"});
    project.checkPdfsUntouched();
}

TEST_CASE("highlights: a newer version with another layout is read-only, not corrupt")
{
    TempProject project;
    const std::string text = R"({"version": 3, "files": [{"path": "sample.pdf"}]})";
    writeFile(project.file(), text);
    auto store = openStore(project);
    CHECK(store->readOnly());
    CHECK_FALSE(store->warnings().empty());
    CHECK(listOf(*store, kSample).empty());
    addFails(*store, kSample, makeHighlight("a"));
    CHECK(readFile(project.file()) == text);
    CHECK(namesIn(project.readerDir()) == Ids{"highlights.json"});
}

TEST_CASE("highlights: files or version of the wrong type is never lost")
{
    std::string text;
    SUBCASE("files is an array") { text = R"({"version": 1, "files": [{"mine": 1}]})"; }
    SUBCASE("files is null") { text = R"({"version": 1, "files": null, "mine": 1})"; }
    SUBCASE("version is a string") { text = R"({"version": "two", "files": {}, "mine": 1})"; }
    SUBCASE("version is null") { text = R"({"version": null, "files": {}, "mine": 1})"; }

    TempProject project;
    writeFile(project.file(), text);
    auto store = openStore(project);
    CHECK_FALSE(store->warnings().empty());
    CHECK(listOf(*store, kSample).empty());

    // Whatever add() does, the old bytes are in place or in a backup.
    std::string error;
    bool ok = false;
    CHECK_NOTHROW(ok = store->add(kSample, makeHighlight("a"), error));
    CHECK(idsOf(*store, kSample) == (ok ? Ids{"a"} : Ids{}));
    bool kept = fs::exists(project.file()) && readFile(project.file()) == text;
    for (const fs::path& backup : backups(project))
        kept = kept || readFile(backup) == text;
    CHECK(kept);
}

TEST_CASE("highlights: a missing version or files key is a version 1 file")
{
    json j;
    SUBCASE("an empty object") { j = json::object(); }
    SUBCASE("no files") { j = json{{"version", 1}}; }
    SUBCASE("no version") { j = json{{"files", json::object()}}; }

    TempProject project;
    writeFile(project.file(), j.dump());
    auto store = openStore(project);
    CHECK_FALSE(store->readOnly());
    CHECK(backups(project).empty());
    addOk(*store, kSample, makeHighlight("a"));
    CHECK(readJson(project).at("version").get<int>() == 1);
    CHECK(idsOf(*openStore(project), kSample) == Ids{"a"});
}

TEST_CASE("highlights: a highlights.json that cannot be read gives a warning, not a crash")
{
    TempProject project;
    fs::create_directories(project.file() / "a-folder");
    auto store = openStore(project);
    CHECK_FALSE(store->warnings().empty());
    CHECK(listOf(*store, kSample).empty());
}

// Item 7: bad entries, unknown fields and duplicates.

TEST_CASE("highlights: a bad entry is skipped with a warning and stays in the file")
{
    std::vector<std::pair<std::string, json>> bads;
    for (const char* field : {"id", "created", "text", "note", "parts"}) {
        json missing = entryJson("bad");
        missing.erase(field);
        bads.emplace_back(std::string("no ") + field, missing);
        json number = entryJson("bad");
        number[field] = 7;
        bads.emplace_back(std::string("a number as ") + field, number);
        json null = entryJson("bad");
        null[field] = nullptr;
        bads.emplace_back(std::string("null as ") + field, null);
    }
    bads.emplace_back("a string as entry", json("bad"));
    bads.emplace_back("null as entry", json(nullptr));
    bads.emplace_back("an array as entry", json::array({1, 2}));

    const auto withPart = [&](const std::string& name, json part) {
        json entry = entryJson("bad");
        // After a good part: one bad part skips the entry.
        entry["parts"].push_back(std::move(part));
        bads.emplace_back(name, entry);
    };
    const json rects = json::array({json::array({1, 2, 3, 4})});
    withPart("a part that is no object", 5);
    withPart("a part without page", {{"rects", rects}});
    withPart("a part without rects", {{"page", 0}});
    withPart("a negative page", {{"page", -1}, {"rects", rects}});
    withPart("a string as page", {{"page", "1"}, {"rects", rects}});
    withPart("half a page", {{"page", 1.5}, {"rects", rects}});
    withPart("a page beyond int", {{"page", 4294967296LL}, {"rects", rects}});
    withPart("rects that are no array", {{"page", 0}, {"rects", "1,2,3,4"}});

    const auto withRect = [&](const std::string& name, json rect) {
        json two = rects;
        two.push_back(std::move(rect));
        json part = json::object();
        part["page"] = 0;
        part["rects"] = two;
        withPart(name, part);
    };
    withRect("a number as rect", 5);
    withRect("three numbers", json::array({1, 2, 3}));
    withRect("five numbers", json::array({1, 2, 3, 4, 5}));
    withRect("a string in a rect", json::array({1, 2, "3", 4}));
    withRect("null in a rect", json::array({1, nullptr, 3, 4}));
    withRect("no width", json::array({1, 2, 0, 4}));
    withRect("no height", json::array({1, 2, 3, 0}));
    withRect("a negative width", json::array({1, 2, -3, 4}));
    withRect("a negative height", json::array({1, 2, 3, -4}));

    for (const auto& [name, bad] : bads) {
        const std::string label = name;
        CAPTURE(label);
        TempProject project;
        writeFile(project.file(),
                  fileJson({{kSample, json::array({entryJson("a"), bad, entryJson("z")})}}).dump());
        auto store = openStore(project);
        CHECK_FALSE(store->warnings().empty());
        CHECK_FALSE(store->readOnly());
        CHECK(backups(project).empty());
        REQUIRE(idsOf(*store, kSample) == Ids{"a", "z"});

        const auto stillThere = [&] {
            const json list = readJson(project).at("files").at(kSample);
            return std::count(list.begin(), list.end(), bad) == 1;
        };
        addOk(*store, kTwocol, makeHighlight("other"));
        CHECK(stillThere());
        addOk(*store, kSample, makeHighlight("new"));
        CHECK(stillThere());
        setNoteOk(*store, kSample, "z", "changed");
        CHECK(stillThere());
        removeOk(*store, kSample, "a");
        CHECK(stillThere());

        auto reopened = openStore(project);
        REQUIRE(idsOf(*reopened, kSample) == Ids{"z", "new"});
        CHECK(listOf(*reopened, kSample)[0].note == "changed");
        CHECK_FALSE(reopened->warnings().empty());
    }
}

TEST_CASE("highlights: a duplicate id in one PDF is skipped and stays in the file")
{
    TempProject project;
    json twin = entryJson("a", "the twin");
    twin["text"] = "other words";
    writeFile(project.file(),
              fileJson({{kSample, json::array({entryJson("a"), twin, entryJson("b")})}}).dump());
    auto store = openStore(project);
    CHECK_FALSE(store->warnings().empty());
    checkSame(listOf(*store, kSample), {makeHighlight("a"), makeHighlight("b")});

    // The change goes to the one that is shown.
    setNoteOk(*store, kSample, "a", "mine");
    const json list = readJson(project).at("files").at(kSample);
    CHECK(std::count(list.begin(), list.end(), twin) == 1);
    checkSame(listOf(*openStore(project), kSample),
              {makeHighlight("a", "some words", "mine"), makeHighlight("b")});
}

TEST_CASE("highlights: a skipped entry cannot be changed and keeps its PDF's key")
{
    TempProject project;
    json bad = entryJson("bad");
    bad.erase("created");
    writeFile(project.file(),
              fileJson({{kSample, json::array({bad, entryJson("a")})}}).dump());
    auto store = openStore(project);
    setNoteFails(*store, kSample, "bad");
    removeFails(*store, kSample, "bad");
    removeOk(*store, kSample, "a");
    CHECK(listOf(*store, kSample).empty());
    checkJson(readJson(project).at("files"), json{{kSample, json::array({bad})}});
}

TEST_CASE("highlights: a PDF whose value is not a list is skipped and kept")
{
    TempProject project;
    const json odd{{"later", "format"}};
    writeFile(project.file(),
              fileJson({{"odd.pdf", odd}, {kSample, json::array({entryJson("a")})}}).dump());
    auto store = openStore(project);
    CHECK_FALSE(store->warnings().empty());
    CHECK(listOf(*store, "odd.pdf").empty());
    CHECK(idsOf(*store, kSample) == Ids{"a"});
    addOk(*store, kSample, makeHighlight("b"));
    checkJson(readJson(project).at("files").at("odd.pdf"), odd);
}

TEST_CASE("highlights: unknown fields at every level are kept")
{
    TempProject project;
    json a = entryJson("a");
    a["colour"] = json{{"name", "green"}, {"alpha", 0.5}};
    a["parts"][0]["quads"] = json::array({1, 2, 3});
    json b = entryJson("b");
    b["tags"] = json::array({"x"});
    json expected = fileJson({{kSample, json::array({a, b})}});
    expected["app"] = json{{"theme", nullptr}};
    writeFile(project.file(), expected.dump());

    auto store = openStore(project);
    CHECK(store->warnings().empty());
    REQUIRE(idsOf(*store, kSample) == Ids{"a", "b"});

    setNoteOk(*store, kSample, "a", "changed");
    expected["files"][kSample][0]["note"] = "changed";
    checkJson(readJson(project), expected);

    addOk(*store, kSample, makeHighlight("c"));
    expected["files"][kSample].push_back(entryJson("c"));
    checkJson(readJson(project), expected);

    addOk(*store, kTwocol, makeHighlight("d"));
    expected["files"][kTwocol] = json::array({entryJson("d")});
    checkJson(readJson(project), expected);

    removeOk(*store, kSample, "b");
    expected["files"][kSample].erase(1);
    checkJson(readJson(project), expected);
}

TEST_CASE("highlights: a failed change does not lose unknown fields")
{
    TempProject project;
    json a = entryJson("a");
    a["colour"] = "green";
    json expected = fileJson({{kSample, json::array({a})}});
    writeFile(project.file(), expected.dump());
    auto store = openStore(project);
    {
        const BlockedFile blocked(project);
        removeFails(*store, kSample, "a");
        setNoteFails(*store, kSample, "a");
    }
    setNoteOk(*store, kSample, "a", "n");
    expected["files"][kSample][0]["note"] = "n";
    checkJson(readJson(project), expected);
}

// Item 8: PDFs that are gone, and empty keys.

TEST_CASE("highlights: highlights of a PDF that is gone stay")
{
    TempProject project;
    const Highlight gone = makeHighlight("g", "from a deleted PDF", "still here");
    writeFile(project.root() / "gone.pdf", "%PDF-1.4\n");
    {
        auto store = openStore(project);
        addOk(*store, "gone.pdf", gone);
    }
    fs::remove(project.root() / "gone.pdf");
    auto store = openStore(project);
    CHECK(store->warnings().empty());
    checkSame(listOf(*store, "gone.pdf"), {gone});
    addOk(*store, kSample, makeHighlight("a"));
    removeOk(*store, kSample, "a");
    checkSame(listOf(*openStore(project), "gone.pdf"), {gone});
    CHECK_FALSE(fs::exists(project.root() / "gone.pdf"));
    project.checkPdfsUntouched();
}

TEST_CASE("highlights: removing the last highlight of a PDF removes its key")
{
    TempProject project;
    auto store = openStore(project);
    addOk(*store, kSample, makeHighlight("a"));
    addOk(*store, kSample, makeHighlight("b"));
    addOk(*store, kTwocol, makeHighlight("c"));

    removeOk(*store, kSample, "a");
    CHECK(readJson(project).at("files").contains(kSample));
    removeOk(*store, kSample, "b");
    CHECK_FALSE(readJson(project).at("files").contains(kSample));
    CHECK(readJson(project).at("files").contains(kTwocol));
    removeOk(*store, kTwocol, "c");
    checkJson(readJson(project), fileJson(json::object()));

    auto reopened = openStore(project);
    CHECK(reopened->warnings().empty());
    addOk(*reopened, kSample, makeHighlight("a"));
    CHECK(idsOf(*openStore(project), kSample) == Ids{"a"});
}

// Done when: the PDFs are unchanged after every operation.

TEST_CASE("highlights: no operation touches a PDF")
{
    TempProject project;
    for (const std::string& rel : {kSample, kTwocol, kUtf8Pdf}) {
        CAPTURE(rel);
        auto store = openStore(project);
        project.checkPdfsUntouched();
        addOk(*store, rel, makeHighlight("a", "words", "note"));
        project.checkPdfsUntouched();
        (void)listOf(*store, rel);
        project.checkPdfsUntouched();
        setNoteOk(*store, rel, "a", "another");
        project.checkPdfsUntouched();
        {
            const BlockedFile blocked(project);
            addFails(*store, rel, makeHighlight("b"));
            setNoteFails(*store, rel, "a");
            removeFails(*store, rel, "a");
            project.checkPdfsUntouched();
        }
        (void)openStore(project);
        project.checkPdfsUntouched();
        removeOk(*store, rel, "a");
        project.checkPdfsUntouched();
    }
}
