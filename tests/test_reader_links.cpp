// M6.6: spec tests for links and special files in a project folder.
//
// The threat is a PDF folder from someone else, whose .reader/ holds links to
// the reader's own files. Each case builds <tmp>/proj, the project, next to
// <tmp>/outside, which stands for those files, and wants every byte and name in
// outside/ to be the same afterwards.
//
// The tests use only Project, HighlightStore, ChatList, Instructions and
// LinkDownload, so how the check is made is free.
//
// Interface choices where the spec is silent (the implementer conforms or files
// a TEST DISPUTE):
//   - With .reader/ or project.json a link, Project::open() may return nullptr
//     with `error`, or a project that shows nothing from the link's target and
//     whose writes fail with `error`. The app shows both.
//   - A link is refused also when it leads to a place inside the project
//     (orchestrator's decision in the task notes) or to nothing.
//   - A link or file at a name earlier versions used for temporary files does
//     not stop a write: the write succeeds and the stale name is gone.
//   - Deleting a chat whose file is a link may remove the link itself or fail
//     with `error`.
//   - openFile() is empty after open() when open_file is not inside the
//     project. A path inside it is kept also when the file is missing, as
//     before.
//   - A chat file that has a second name (a hard link) may be refused or
//     replaced, but the text under the other name must not change: goal line.
//     The spec names only symlinks and junctions.
//   - CLAUDE.md as a link out of the project is refused (spec 5). A link that
//     stays inside, such as CLAUDE.md -> AGENTS.md, is left to
//     test_instructions_save.cpp, which wants it to keep working.
//   - Highlights stored under a path outside the project are not shown, but
//     stay in the file. The case of a PDF that is a link out of the project is
//     not tested: such PDFs are listed and can be opened by the user, and their
//     highlights would silently disappear.
//   - Not visible from outside, so for the reviewer: O_EXCL on temporary files
//     and the seed of their names.
//
// Links need a privilege on Windows. There a case is skipped when they cannot be
// made, and folder links fall back to junctions, which need none. FIFOs, hard
// limits and races are POSIX only.
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>

#include "chat/ChatList.h"
#include "project/Highlights.h"
#include "project/Instructions.h"
#include "project/LinkDownload.h"
#include "project/Project.h"

#include <nlohmann/json.hpp>

#ifndef _WIN32
#include <csignal>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#endif
#ifdef __linux__
#include <sys/inotify.h>
#endif

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

namespace fs = std::filesystem;
using nlohmann::json;

namespace {

const std::string kChat = "11111111-2222-4333-8444-555555555555";
const std::string kPdf = "paper.pdf";
// "papers/a<umlaut> <two CJK letters>.pdf" in UTF-8.
const std::string kUtf8Pdf = "papers/\xC3\xA4 \xE8\xAB\x96\xE6\x96\x87.pdf";

fs::path fromUtf8(const std::string& text)
{
    return fs::path(std::u8string(text.begin(), text.end()));
}

std::string toUtf8(const fs::path& path)
{
    const std::u8string text = path.generic_u8string();
    return std::string(text.begin(), text.end());
}

class TempDir
{
public:
    TempDir()
    {
        static std::atomic<int> counter{0};
        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        m_path = fs::temp_directory_path()
            / ("agentic-reader-test-reader-links-" + std::to_string(stamp) + "-"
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

void writeFile(const fs::path& path, const std::string& content)
{
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << content;
    out.close();
    REQUIRE(out.good());
}

std::string readFile(const fs::path& path)
{
    std::ifstream in(path, std::ios::binary);
    REQUIRE(in.good());
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

fs::file_type typeOf(const fs::path& path)
{
    std::error_code ec;
    return fs::symlink_status(path, ec).type();
}

bool nothingAt(const fs::path& path)
{
    return typeOf(path) == fs::file_type::not_found;
}

// Every name under `dir` with the bytes of the regular files.
std::map<std::string, std::string> snapshot(const fs::path& dir)
{
    std::map<std::string, std::string> found;
    for (const fs::directory_entry& entry : fs::recursive_directory_iterator(dir)) {
        const bool regular = typeOf(entry.path()) == fs::file_type::regular;
        found[toUtf8(entry.path().lexically_relative(dir))] =
            regular ? "file:" + readFile(entry.path()) : "other";
    }
    return found;
}

std::set<std::string> names(const fs::path& dir)
{
    std::set<std::string> found;
    for (const fs::directory_entry& entry : fs::directory_iterator(dir))
        found.insert(toUtf8(entry.path().filename()));
    return found;
}

bool linkFile(const fs::path& target, const fs::path& link)
{
    std::error_code ec;
    fs::create_symlink(target, link, ec);
#ifndef _WIN32
    REQUIRE_MESSAGE(!ec, ec.message());
#endif
    return !ec;
}

bool linkDir(const fs::path& target, const fs::path& link)
{
    std::error_code ec;
    fs::create_directory_symlink(target, link, ec);
#ifdef _WIN32
    if (ec) {
        // The temp folder has no character that cmd treats specially in quotes.
        const std::string command = "mklink /J \"" + fs::path(link).make_preferred().string()
            + "\" \"" + fs::path(target).make_preferred().string() + "\" >nul 2>nul";
        return std::system(command.c_str()) == 0;
    }
#else
    REQUIRE_MESSAGE(!ec, ec.message());
#endif
    return !ec;
}

#define LINK_OR_SKIP(made)                                                                         \
    if (!(made)) {                                                                                 \
        MESSAGE("skipped: this system does not let the test create links");                        \
        return;                                                                                    \
    }

std::string projectText(const std::string& openFile, const std::string& title)
{
    return json{{"version", 1},
                {"open_file", openFile.empty() ? json(nullptr) : json(openFile)},
                {"files", {{kPdf, {{"last_page", 2}, {"zoom", "fit-page"}}}}},
                {"chats",
                 {{{"id", kChat},
                   {"title", title},
                   {"session_id", nullptr},
                   {"created", "2026-01-01T00:00:00.000Z"},
                   {"updated", "2026-01-01T00:00:00.000Z"}}}}}
               .dump(2)
        + "\n";
}

std::string chatLine(const std::string& text)
{
    return json{{"role", "user"}, {"text", text}, {"ts", "t"}}.dump() + "\n";
}

Highlight highlight(const std::string& id, const std::string& text)
{
    return Highlight{id, "2026-01-01T00:00:00.000Z", text, "", {{0, {{10, 20, 30, 40}}}}};
}

std::string highlightsText(const std::string& rel, const std::string& text)
{
    const json entry{{"id", "h1"},
                     {"created", "t"},
                     {"text", text},
                     {"note", ""},
                     {"parts", {{{"page", 0}, {"rects", {{10, 20, 30, 40}}}}}}};
    return json{{"version", 1}, {"files", {{rel, json::array({entry})}}}}.dump(2) + "\n";
}

ChatMessage message(const std::string& text)
{
    return ChatMessage{"user", text, "t", std::nullopt};
}

// proj/ with one PDF and an empty .reader/chats/, and outside/ with the files
// that must not change.
struct World
{
    TempDir tmp;
    fs::path root = tmp.path() / "proj";
    fs::path reader = root / ".reader";
    fs::path chats = reader / "chats";
    fs::path chatFile = chats / (kChat + ".jsonl");
    fs::path projectFile = reader / "project.json";
    fs::path highlightsFile = reader / "highlights.json";
    fs::path outside = tmp.path() / "outside";
    std::map<std::string, std::string> before;

    World()
    {
        fs::create_directories(chats);
        fs::create_directories(outside);
        writeFile(root / kPdf, "%PDF-1.4\n");
        writeFile(outside / "rc", "export SECRET=1\n");
        seal();
    }

    // Call after the last change to outside/.
    void seal() { before = snapshot(outside); }
    bool untouched() const { return snapshot(outside) == before; }
};

fs::path withSuffix(fs::path path, const std::string& suffix)
{
    path += suffix;
    return path;
}

std::unique_ptr<Project> openOk(const fs::path& root)
{
    std::string error;
    auto project = Project::open(root, error);
    REQUIRE_MESSAGE(project, error);
    return project;
}

// `done` is false and `error` says why.
#define CHECK_REFUSED(call)                                                                        \
    do {                                                                                           \
        std::string error;                                                                         \
        CHECK_FALSE(call);                                                                         \
        CHECK_FALSE(error.empty());                                                                \
    } while (false)

#define CHECK_WORKS(call)                                                                          \
    do {                                                                                           \
        std::string error;                                                                         \
        const bool worked = (call);                                                                \
        CHECK_MESSAGE(worked, error);                                                              \
    } while (false)

// Runs a delete, which may work or fail but not fail without a reason.
#define CHECK_DELETE(call)                                                                         \
    do {                                                                                           \
        std::string error;                                                                         \
        if (!(call))                                                                               \
            CHECK_FALSE(error.empty());                                                            \
    } while (false)

} // namespace

// ---------------------------------------------------------------------------
// project.json
// ---------------------------------------------------------------------------

TEST_CASE("reader_links: project.json as a link is not read or written")
{
    World w;
    fs::path target = w.outside / "target";
    SUBCASE("to a valid project.json") { writeFile(target, projectText(kPdf, "SECRET")); }
    SUBCASE("to a file that is not JSON") { writeFile(target, "export SECRET=1\n"); }
    SUBCASE("to an empty file") { writeFile(target, ""); }
    SUBCASE("to nothing") {}
    SUBCASE("to a file inside the project")
    {
        target = w.root / "data.json";
        writeFile(target, projectText(kPdf, "SECRET"));
    }
    w.seal();
    const bool existed = !nothingAt(target);
    const std::string old = existed ? readFile(target) : std::string();
    LINK_OR_SKIP(linkFile(target, w.projectFile));

    std::string openError;
    if (auto project = Project::open(w.root, openError)) {
        CHECK(project->chats().empty());
        CHECK(project->files().empty());
        CHECK(project->openFile().empty());
        project->setOpenFile(kPdf);
        CHECK_REFUSED(project->save(error));
    } else {
        CHECK_FALSE(openError.empty());
    }
    CHECK(w.untouched());
    CHECK(nothingAt(target) == !existed);
    if (existed)
        CHECK(readFile(target) == old);
}

TEST_CASE("reader_links: project.json that becomes a link after open is not written")
{
    World w;
    auto project = openOk(w.root);
    CHECK_WORKS(project->save(error));
    fs::remove(w.projectFile);
    LINK_OR_SKIP(linkFile(w.outside / "rc", w.projectFile));

    CHECK_REFUSED(project->save(error));
    CHECK(w.untouched());

    // Rename goes through save(). The new title stays in the list.
    ChatInfo chat;
    chat.id = kChat;
    chat.title = "old";
    project->setChats({chat});
    ChatList list(project.get());
    CHECK_REFUSED(list.rename(kChat, "new", error));
    REQUIRE(list.find(kChat));
    CHECK(list.find(kChat)->title == "new");
    CHECK(w.untouched());
}

TEST_CASE("reader_links: a link at project.json.tmp is not followed")
{
    World w;
    const fs::path stale = withSuffix(w.projectFile, ".tmp");
    fs::path target = w.outside / "rc";
    bool broken = false;
    SUBCASE("save, link to a file") {}
    SUBCASE("save, link to nothing") { target = w.outside / "new"; }
    SUBCASE("backup of a broken project.json, link to a file") { broken = true; }
    SUBCASE("backup of a broken project.json, link to nothing")
    {
        broken = true;
        target = w.outside / "new";
    }
    writeFile(w.projectFile, broken ? "{ broken" : projectText(kPdf, "mine"));
    LINK_OR_SKIP(linkFile(target, stale));

    {
        auto project = openOk(w.root);
        CHECK(project->warnings().empty() == !broken);
        CHECK(w.untouched());
        project->setOpenFile("other.pdf");
        CHECK_WORKS(project->save(error));
    }
    CHECK(w.untouched());
    CHECK(typeOf(w.projectFile) == fs::file_type::regular);
    CHECK(nothingAt(stale));
    CHECK(openOk(w.root)->openFile() == "other.pdf");
    if (broken) {
        bool kept = false;
        for (const std::string& name : names(w.reader)) {
            if (name.starts_with("project.json.bak-"))
                kept = readFile(w.reader / name) == "{ broken";
        }
        CHECK(kept);
    }
}

// ---------------------------------------------------------------------------
// highlights.json
// ---------------------------------------------------------------------------

TEST_CASE("reader_links: highlights.json as a link is not read or written")
{
    World w;
    const fs::path target = w.outside / "target";
    SUBCASE("to valid highlights") { writeFile(target, highlightsText(kPdf, "SECRET")); }
    SUBCASE("to a file that is not JSON") { writeFile(target, "export SECRET=1\n"); }
    SUBCASE("to nothing") {}
    w.seal();
    LINK_OR_SKIP(linkFile(target, w.highlightsFile));

    auto store = HighlightStore::open(w.root);
    REQUIRE(store);
    CHECK(store->forFile(kPdf).empty());
    CHECK_REFUSED(store->add(kPdf, highlight("n1", "new"), error));
    CHECK(store->forFile(kPdf).empty());
    CHECK(w.untouched());
}

TEST_CASE("reader_links: highlights.json that becomes a link after open is not written")
{
    World w;
    auto store = HighlightStore::open(w.root);
    REQUIRE(store);
    CHECK_WORKS(store->add(kPdf, highlight("n1", "first"), error));
    fs::remove(w.highlightsFile);
    LINK_OR_SKIP(linkFile(w.outside / "rc", w.highlightsFile));

    CHECK_REFUSED(store->add(kPdf, highlight("n2", "second"), error));
    CHECK_REFUSED(store->setNote(kPdf, "n1", "note", error));
    CHECK_REFUSED(store->remove(kPdf, "n1", error));
    CHECK(w.untouched());
    // Nothing was changed.
    REQUIRE(store->forFile(kPdf).size() == 1);
    CHECK(store->forFile(kPdf)[0].note.empty());
}

TEST_CASE("reader_links: a link at highlights.json.tmp is not followed")
{
    World w;
    const fs::path stale = withSuffix(w.highlightsFile, ".tmp");
    fs::path target = w.outside / "rc";
    SUBCASE("to a file") {}
    SUBCASE("to nothing") { target = w.outside / "new"; }
    LINK_OR_SKIP(linkFile(target, stale));

    auto store = HighlightStore::open(w.root);
    REQUIRE(store);
    CHECK_WORKS(store->add(kPdf, highlight("n1", "first"), error));
    CHECK_WORKS(store->setNote(kPdf, "n1", "note", error));
    CHECK(w.untouched());
    CHECK(typeOf(w.highlightsFile) == fs::file_type::regular);
    CHECK(nothingAt(stale));
    const auto again = HighlightStore::open(w.root);
    REQUIRE(again->forFile(kPdf).size() == 1);
    CHECK(again->forFile(kPdf)[0].note == "note");
}

// ---------------------------------------------------------------------------
// chats/<id>.jsonl
// ---------------------------------------------------------------------------

TEST_CASE("reader_links: a chat file as a link is not read, appended to or emptied")
{
    World w;
    fs::path target = w.outside / "rc";
    SUBCASE("to a file") {}
    SUBCASE("to a transcript")
    {
        target = w.outside / "chat.jsonl";
        writeFile(target, chatLine("SECRET"));
    }
    SUBCASE("to a file without a line end at the end") { writeFile(target, "alias x=y"); }
    SUBCASE("to nothing") { target = w.outside / "new"; }
    w.seal();
    auto project = openOk(w.root);
    LINK_OR_SKIP(linkFile(target, w.chatFile));

    CHECK(project->transcript(kChat).empty());
    CHECK_REFUSED(project->appendMessage(kChat, message("$(touch x)"), error));
    CHECK(w.untouched());
    CHECK_DELETE(project->removeTranscript(kChat, error));
    CHECK(w.untouched());
}

TEST_CASE("reader_links: a chat list on a linked chat file reports the error and goes on")
{
    World w;
    writeFile(w.projectFile, projectText(kPdf, "title"));
    LINK_OR_SKIP(linkFile(w.outside / "rc", w.chatFile));
    auto project = openOk(w.root);
    ChatList list(project.get());

    CHECK_REFUSED(list.addUserMessage(kChat, "question", error));
    CHECK_REFUSED(list.addResult(kChat, "answer", protocol::Result{}, error));
    CHECK_REFUSED(list.addIncompleteReply(kChat, "part", error));
    CHECK(w.untouched());
    const auto shown = list.transcript(kChat);
    REQUIRE(shown.size() == 3);
    CHECK(shown[0].text == "question");
    CHECK(shown[1].text == "answer");
    CHECK(shown[2].text == "part");
    CHECK_WORKS(list.rename(kChat, "renamed", error));
    CHECK_DELETE(list.remove(kChat, error));
    CHECK(w.untouched());

    // Another chat of the same project is not affected.
    std::string error;
    const std::string other = list.create(error);
    CHECK_WORKS(list.addUserMessage(other, "fine", error));
    CHECK(project->transcript(other).size() == 1);
}

TEST_CASE("reader_links: a link at the old temporary name of a chat is not followed")
{
    World w;
    const fs::path stale = withSuffix(w.chatFile, ".tmp");
    fs::path target = w.outside / "rc";
    SUBCASE("to a file") {}
    SUBCASE("to nothing") { target = w.outside / "new"; }
    auto project = openOk(w.root);
    LINK_OR_SKIP(linkFile(target, stale));

    CHECK_WORKS(project->appendMessage(kChat, message("hello"), error));
    CHECK(nothingAt(stale));
    CHECK(w.untouched());
    CHECK(project->transcript(kChat).size() == 1);

    LINK_OR_SKIP(linkFile(target, stale));
    CHECK_WORKS(project->removeTranscript(kChat, error));
    CHECK(nothingAt(w.chatFile));
    CHECK(w.untouched());
}

// ---------------------------------------------------------------------------
// chats/ and .reader/
// ---------------------------------------------------------------------------

// The check belongs to each write, so the link is made before or after open().
static void checkLinkedChats(bool afterOpen)
{
    World w;
    fs::path target = w.outside / "chats";
    SUBCASE("to a folder outside with a chat of this id")
    {
        fs::create_directory(target);
        writeFile(target / (kChat + ".jsonl"), chatLine("SECRET"));
        writeFile(target / (kChat + ".jsonl.tmp"), "someone's file\n");
    }
    SUBCASE("to an empty folder outside") { fs::create_directory(target); }
    SUBCASE("to nothing") {}
    SUBCASE("to a folder inside the project")
    {
        target = w.root / "papers";
        fs::create_directory(target);
        writeFile(target / (kChat + ".jsonl"), chatLine("SECRET"));
    }
    w.seal();
    const bool inside = target.parent_path() == w.root;
    const auto insideBefore = inside ? snapshot(target) : std::map<std::string, std::string>{};
    writeFile(w.projectFile, projectText(kPdf, "title"));

    std::unique_ptr<Project> project;
    if (afterOpen)
        project = openOk(w.root);
    fs::remove(w.chats);
    LINK_OR_SKIP(linkDir(target, w.chats));
    if (!afterOpen) {
        std::string error;
        project = Project::open(w.root, error);
        if (!project)
            CHECK_FALSE(error.empty());
    }
    if (project) {
        CHECK(project->transcript(kChat).empty());
        CHECK_REFUSED(project->appendMessage(kChat, message("hello"), error));
        CHECK_DELETE(project->removeTranscript(kChat, error));
        ChatList list(project.get());
        CHECK_REFUSED(list.addUserMessage(kChat, "question", error));
        CHECK(list.transcript(kChat).size() == 1);
        CHECK_DELETE(list.remove(kChat, error));
    }
    CHECK(w.untouched());
    if (inside)
        CHECK(snapshot(target) == insideBefore);
}

TEST_CASE("reader_links: chats/ as a link before open is not used")
{
    checkLinkedChats(false);
}

TEST_CASE("reader_links: chats/ that becomes a link after open is not used")
{
    checkLinkedChats(true);
}

static void checkLinkedReader(bool afterOpen)
{
    World w;
    const fs::path target = w.outside / "reader";
    fs::create_directories(target);
    bool gone = false;
    SUBCASE("to a folder with a valid project")
    {
        fs::create_directory(target / "chats");
        writeFile(target / "project.json", projectText(kPdf, "SECRET"));
        writeFile(target / "highlights.json", highlightsText(kPdf, "SECRET"));
        writeFile(target / "chats" / (kChat + ".jsonl"), chatLine("SECRET"));
    }
    SUBCASE("to a folder with broken files")
    {
        writeFile(target / "project.json", "{ broken");
        writeFile(target / "highlights.json", "{ broken");
    }
    SUBCASE("to a folder with files at the old temporary names")
    {
        writeFile(target / "project.json.tmp", "someone's file\n");
        writeFile(target / "highlights.json.tmp", "someone's file\n");
    }
    SUBCASE("to an empty folder") {}
    SUBCASE("to nothing")
    {
        fs::remove(target);
        gone = true;
    }
    w.seal();

    if (!afterOpen) {
        fs::remove_all(w.reader);
        LINK_OR_SKIP(linkDir(target, w.reader));
        std::string openError;
        if (auto project = Project::open(w.root, openError)) {
            CHECK(project->chats().empty());
            CHECK_REFUSED(project->save(error));
            CHECK_REFUSED(project->appendMessage(kChat, message("hello"), error));
        } else {
            CHECK_FALSE(openError.empty());
        }
    }
    if (afterOpen) {
        auto project = openOk(w.root);
        fs::remove_all(w.reader);
        LINK_OR_SKIP(linkDir(target, w.reader));
        CHECK_REFUSED(project->save(error));
        CHECK(project->transcript(kChat).empty());
        CHECK_REFUSED(project->appendMessage(kChat, message("hello"), error));
        CHECK_DELETE(project->removeTranscript(kChat, error));
    }
    CHECK(w.untouched());

    auto store = HighlightStore::open(w.root);
    REQUIRE(store);
    CHECK(store->forFile(kPdf).empty());
    CHECK_REFUSED(store->add(kPdf, highlight("n1", "new"), error));
    CHECK(w.untouched());
    CHECK(nothingAt(target) == gone);
}

TEST_CASE("reader_links: .reader/ as a link before open is not used")
{
    checkLinkedReader(false);
}

TEST_CASE("reader_links: .reader/ that becomes a link after open is not used")
{
    checkLinkedReader(true);
}

// ---------------------------------------------------------------------------
// CLAUDE.md and downloads
// ---------------------------------------------------------------------------

TEST_CASE("reader_links: CLAUDE.md as a link out of the project is not written")
{
    World w;
    const fs::path instructions = w.root / "CLAUDE.md";
    SUBCASE("absolute link") { LINK_OR_SKIP(linkFile(w.outside / "rc", instructions)); }
    SUBCASE("relative link")
    {
        LINK_OR_SKIP(linkFile(fs::path("..") / "outside" / "rc", instructions));
    }
    SUBCASE("link to nothing") { LINK_OR_SKIP(linkFile(w.outside / "new", instructions)); }
    SUBCASE("through a second link in the project")
    {
        LINK_OR_SKIP(linkFile(w.outside / "rc", w.root / "notes.md"));
        LINK_OR_SKIP(linkFile("notes.md", instructions));
    }
    SUBCASE("through a linked folder in the project")
    {
        LINK_OR_SKIP(linkDir(w.outside, w.root / "docs"));
        LINK_OR_SKIP(linkFile(fs::path("docs") / "rc", instructions));
    }
    SUBCASE("into a linked folder in the project, to nothing")
    {
        LINK_OR_SKIP(linkDir(w.outside, w.root / "docs"));
        LINK_OR_SKIP(linkFile(fs::path("docs") / "new", instructions));
    }
    const auto entries = names(w.root);

    CHECK_REFUSED(saveInstructions(w.root, "new text\n", error));
    CHECK(w.untouched());
    CHECK(names(w.root) == entries);
}

TEST_CASE("reader_links: CLAUDE.md is saved as before in an ordinary project")
{
    World w;
    fs::path root = w.root;
    SUBCASE("opened by its path") {}
    SUBCASE("opened through a link")
    {
        root = w.tmp.path() / "shortcut";
        LINK_OR_SKIP(linkDir(w.root, root));
    }
    CHECK_WORKS(saveInstructions(root, "first\n", error));
    CHECK_WORKS(saveInstructions(root, "second\n", error));
    CHECK(readFile(w.root / "CLAUDE.md") == "second\n");
    std::string text;
    CHECK_WORKS(loadInstructions(root, text, error));
    CHECK(text == "second\n");
    CHECK(names(w.root) == std::set<std::string>{".reader", "CLAUDE.md", kPdf});
}

TEST_CASE("reader_links: a download does not take the name of a link")
{
    World w;
    LINK_OR_SKIP(linkFile(w.outside / "rc", w.root / "live.pdf"));
    LINK_OR_SKIP(linkFile(w.outside / "new", w.root / "dangling.pdf"));
    CHECK_FALSE(checkFileName("live", w.root).error.empty());
    CHECK_FALSE(checkFileName("dangling.pdf", w.root).error.empty());
    CHECK(checkFileName("free", w.root).name == "free.pdf");

    const fs::path shortcut = w.tmp.path() / "shortcut";
    LINK_OR_SKIP(linkDir(w.root, shortcut));
    CHECK(checkFileName("free", shortcut).name == "free.pdf");
    CHECK(w.untouched());
}

// ---------------------------------------------------------------------------
// open_file and the paths in highlights.json
// ---------------------------------------------------------------------------

TEST_CASE("reader_links: open_file outside the project is ignored")
{
    World w;
    writeFile(w.outside / "secret.pdf", "%PDF-1.4\n");
    fs::create_directory(w.root / "papers");
    // A folder whose name starts like the project's.
    fs::create_directory(w.tmp.path() / "proj2");
    writeFile(w.tmp.path() / "proj2" / "b.pdf", "%PDF-1.4\n");
    w.seal();

    std::string openFile;
    SUBCASE("absolute path") { openFile = toUtf8(w.outside / "secret.pdf"); }
    SUBCASE("..") { openFile = "../outside/secret.pdf"; }
    SUBCASE(".. after a folder") { openFile = "papers/../../outside/secret.pdf"; }
    SUBCASE(".. after a missing folder") { openFile = "gone/../../outside/secret.pdf"; }
    SUBCASE("a folder with the same start") { openFile = "../proj2/b.pdf"; }
    SUBCASE("missing file outside") { openFile = "../outside/gone.pdf"; }
#ifdef _WIN32
    SUBCASE("backslashes") { openFile = "..\\outside\\secret.pdf"; }
#endif
    SUBCASE("a link to a file outside")
    {
        LINK_OR_SKIP(linkFile(w.outside / "secret.pdf", w.root / "papers" / "a.pdf"));
        openFile = "papers/a.pdf";
    }
    SUBCASE("a relative link to a file outside")
    {
        LINK_OR_SKIP(linkFile(fs::path("..") / "outside" / "secret.pdf", w.root / "a.pdf"));
        openFile = "a.pdf";
    }
    SUBCASE("below a link to a folder outside")
    {
        LINK_OR_SKIP(linkDir(w.outside, w.root / "more"));
        openFile = "more/secret.pdf";
    }
    writeFile(w.projectFile, projectText(openFile, "title"));

    auto project = openOk(w.root);
    CHECK(project->openFile().empty());
    // The rest of the project is still there.
    CHECK(project->chats().size() == 1);
    CHECK(project->files().count(kPdf) == 1);
    project->setOpenFile(kPdf);
    CHECK_WORKS(project->save(error));
    CHECK(openOk(w.root)->openFile() == kPdf);
    CHECK(w.untouched());
}

TEST_CASE("reader_links: open_file inside the project is kept")
{
    World w;
    fs::create_directory(w.root / "papers");
    fs::path root = w.root;
    std::string openFile;
    SUBCASE("a file") { openFile = kPdf; }
    SUBCASE("a UTF-8 name")
    {
        openFile = kUtf8Pdf;
        writeFile(w.root / fromUtf8(kUtf8Pdf), "%PDF-1.4\n");
    }
    SUBCASE("a missing file") { openFile = "papers/gone.pdf"; }
    SUBCASE("a missing folder") { openFile = "gone/gone.pdf"; }
    SUBCASE("a name that starts with two dots") { openFile = "..notes.pdf"; }
    SUBCASE("a link to another file of the project")
    {
        LINK_OR_SKIP(linkFile(fs::path("..") / kPdf, w.root / "papers" / "a.pdf"));
        openFile = "papers/a.pdf";
    }
    SUBCASE("a project opened through a link")
    {
        root = w.tmp.path() / "shortcut";
        LINK_OR_SKIP(linkDir(w.root, root));
        openFile = kPdf;
    }
    writeFile(w.projectFile, projectText(openFile, "title"));
    CHECK(openOk(root)->openFile() == openFile);
}

TEST_CASE("reader_links: an open_file that cannot be resolved does not stop the project")
{
    World w;
    std::string openFile;
    SUBCASE("a very long name") { openFile = std::string(5000, 'a') + ".pdf"; }
    SUBCASE("a zero byte") { openFile = std::string("a\0b.pdf", 7); }
    SUBCASE("a link to itself")
    {
        LINK_OR_SKIP(linkFile("loop.pdf", w.root / "loop.pdf"));
        openFile = "loop.pdf";
    }
    writeFile(w.projectFile, projectText(openFile, "title"));
    CHECK(openOk(w.root)->chats().size() == 1);
}

TEST_CASE("reader_links: highlights under a path outside the project are not shown but kept")
{
    World w;
    std::string rel;
    SUBCASE("absolute path") { rel = toUtf8(w.outside / "secret.pdf"); }
    SUBCASE("..") { rel = "../outside/secret.pdf"; }
    SUBCASE(".. after a folder") { rel = "papers/../../outside/secret.pdf"; }
    writeFile(w.outside / "secret.pdf", "%PDF-1.4\n");
    w.seal();
    writeFile(w.highlightsFile, highlightsText(rel, "planted"));

    auto store = HighlightStore::open(w.root);
    REQUIRE(store);
    CHECK(store->forFile(rel).empty());
    CHECK_FALSE(store->readOnly());
    CHECK_WORKS(store->add(kPdf, highlight("n1", "mine"), error));
    const json saved = json::parse(readFile(w.highlightsFile));
    CHECK(saved["files"].contains(rel));
    CHECK(HighlightStore::open(w.root)->forFile(kPdf).size() == 1);
    CHECK(w.untouched());
}

// ---------------------------------------------------------------------------
// Projects without links go on as before
// ---------------------------------------------------------------------------

TEST_CASE("reader_links: an ordinary project and one opened through a link are kept")
{
    World w;
    fs::path root = w.root;
    fs::remove_all(w.reader);
    SUBCASE("opened by its path") {}
    SUBCASE("opened through a link")
    {
        root = w.tmp.path() / "shortcut";
        LINK_OR_SKIP(linkDir(w.root, root));
    }
    SUBCASE("below a linked folder")
    {
        const fs::path parent = w.tmp.path() / "elsewhere";
        LINK_OR_SKIP(linkDir(w.tmp.path(), parent));
        root = parent / "proj";
    }
    std::string id;
    {
        auto project = openOk(root);
        CHECK(project->warnings().empty());
        CHECK_FALSE(project->readOnly());
        CHECK(project->pdfs() == std::vector<std::string>{kPdf});
        project->setOpenFile(kPdf);
        ChatList list(project.get());
        std::string error;
        id = list.create(error);
        CHECK(error.empty());
        CHECK_WORKS(list.addUserMessage(id, "question", error));
        CHECK_WORKS(list.addResult(id, "answer", protocol::Result{}, error));
        CHECK_WORKS(list.rename(id, "renamed", error));
        CHECK_WORKS(HighlightStore::open(root)->add(kPdf, highlight("n1", "mine"), error));
    }
    CHECK(names(w.reader) == std::set<std::string>{"chats", "highlights.json", "project.json"});
    CHECK(names(w.chats) == std::set<std::string>{id + ".jsonl"});

    auto project = openOk(root);
    CHECK(project->warnings().empty());
    CHECK(project->openFile() == kPdf);
    ChatList list(project.get());
    REQUIRE(list.find(id));
    CHECK(list.find(id)->title == "renamed");
    CHECK(list.transcript(id).size() == 2);
    CHECK(HighlightStore::open(root)->forFile(kPdf).size() == 1);
    CHECK_WORKS(list.remove(id, error));
    CHECK(names(w.chats).empty());
}

TEST_CASE("reader_links: stale temporary files of earlier versions are removed")
{
    World w;
    writeFile(w.projectFile, projectText(kPdf, "title"));
    writeFile(w.highlightsFile, highlightsText(kPdf, "mine"));
    writeFile(w.chatFile, chatLine("hello"));
    const fs::path stale[] = {withSuffix(w.projectFile, ".tmp"),
                              withSuffix(w.highlightsFile, ".tmp"),
                              withSuffix(w.chatFile, ".tmp")};
    for (const fs::path& path : stale)
        writeFile(path, "half a fi");

    auto project = openOk(w.root);
    CHECK(project->chats().size() == 1);
    CHECK_WORKS(project->save(error));
    CHECK_WORKS(project->appendMessage(kChat, message("again"), error));
    auto store = HighlightStore::open(w.root);
    REQUIRE(store->forFile(kPdf).size() == 1);
    CHECK_WORKS(store->add(kPdf, highlight("n2", "more"), error));

    for (const fs::path& path : stale)
        CHECK_MESSAGE(nothingAt(path), path.filename().string());
    CHECK(project->transcript(kChat).size() == 2);
}

TEST_CASE("reader_links: a folder at an old temporary name does not stop a save")
{
    World w;
    for (const fs::path& file : {w.projectFile, w.highlightsFile}) {
        fs::create_directory(withSuffix(file, ".tmp"));
        writeFile(withSuffix(file, ".tmp") / "keep", "mine\n");
    }
    auto project = openOk(w.root);
    project->setOpenFile(kPdf);
    CHECK_WORKS(project->save(error));
    CHECK_WORKS(HighlightStore::open(w.root)->add(kPdf, highlight("n1", "mine"), error));
    CHECK(openOk(w.root)->openFile() == kPdf);
    CHECK(readFile(withSuffix(w.projectFile, ".tmp") / "keep") == "mine\n");
}

// ---------------------------------------------------------------------------
// Hard links
// ---------------------------------------------------------------------------

TEST_CASE("reader_links: files with a second name outside the project")
{
    World w;
    writeFile(w.outside / "project", projectText(kPdf, "title"));
    writeFile(w.outside / "highlights", highlightsText(kPdf, "mine"));
    writeFile(w.outside / "chat", chatLine("hello"));
    w.seal();
    std::error_code ec;
    fs::create_hard_link(w.outside / "project", w.projectFile, ec);
    if (!ec)
        fs::create_hard_link(w.outside / "highlights", w.highlightsFile, ec);
    if (!ec)
        fs::create_hard_link(w.outside / "chat", w.chatFile, ec);
    LINK_OR_SKIP(!ec);

    auto project = openOk(w.root);
    project->setOpenFile("other.pdf");
    std::string error;
    if (!project->save(error))
        CHECK_FALSE(error.empty());
    if (!HighlightStore::open(w.root)->add(kPdf, highlight("n1", "new"), error))
        CHECK_FALSE(error.empty());
    CHECK(w.untouched());

    error.clear();
    const bool appended = project->appendMessage(kChat, message("again"), error);
    CHECK(error.empty() == appended);
    CHECK(w.untouched());
    if (appended)
        CHECK(project->transcript(kChat).size() == 2);
    CHECK_DELETE(project->removeTranscript(kChat, error));
    CHECK(w.untouched());
}

#ifndef _WIN32

// ---------------------------------------------------------------------------
// FIFOs
// ---------------------------------------------------------------------------

namespace {

constexpr int kTimeoutSeconds = 20;

// Runs `work` in a child process and gives its exit code, or nullopt when it
// did not end in time. A read or write that blocks on a FIFO cannot be stopped
// from inside the process.
std::optional<int> inChild(const std::function<int()>& work)
{
    const pid_t pid = fork();
    REQUIRE(pid >= 0);
    if (pid == 0) {
        int code = 99;
        try {
            code = work();
        } catch (...) {
            code = 98;
        }
        _exit(code);
    }
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(kTimeoutSeconds);
    int status = 0;
    while (waitpid(pid, &status, WNOHANG) == 0) {
        if (std::chrono::steady_clock::now() > end) {
            kill(pid, SIGKILL);
            waitpid(pid, &status, 0);
            return std::nullopt;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return WIFEXITED(status) ? WEXITSTATUS(status) : 97;
}

void makeFifo(const fs::path& path)
{
    REQUIRE(mkfifo(path.c_str(), 0600) == 0);
}

// Exit codes of the children below: 0 is right, others name the wrong step.
#define CHECK_CHILD(work)                                                                          \
    do {                                                                                           \
        const std::optional<int> code = inChild(work);                                             \
        CHECK_MESSAGE(code.has_value(), "the app would hang: no end after the time limit");        \
        if (code)                                                                                  \
            CHECK(*code == 0);                                                                     \
    } while (false)

} // namespace

TEST_CASE("reader_links: a FIFO at project.json does not hang")
{
    World w;
    makeFifo(w.projectFile);
    CHECK_CHILD([&] {
        std::string error;
        auto project = Project::open(w.root, error);
        if (!project)
            return error.empty() ? 1 : 0;
        error.clear();
        return project->save(error) || !error.empty() ? 0 : 2;
    });
}

TEST_CASE("reader_links: a FIFO at project.json.tmp does not hang or stop a save")
{
    World w;
    makeFifo(withSuffix(w.projectFile, ".tmp"));
    SUBCASE("save") {}
    SUBCASE("backup of a broken file") { writeFile(w.projectFile, "{ broken"); }
    CHECK_CHILD([&] {
        std::string error;
        auto project = Project::open(w.root, error);
        if (!project)
            return 1;
        project->setOpenFile(kPdf);
        if (!project->save(error))
            return 2;
        project = Project::open(w.root, error);
        return project && project->openFile() == kPdf ? 0 : 3;
    });
}

TEST_CASE("reader_links: a FIFO at highlights.json or its temporary name does not hang")
{
    World w;
    bool mustWork = false;
    SUBCASE("highlights.json") { makeFifo(w.highlightsFile); }
    SUBCASE("highlights.json.tmp")
    {
        makeFifo(withSuffix(w.highlightsFile, ".tmp"));
        mustWork = true;
    }
    CHECK_CHILD([&] {
        auto store = HighlightStore::open(w.root);
        std::string error;
        if (store->add(kPdf, highlight("n1", "mine"), error))
            return 0;
        return mustWork || error.empty() ? 1 : 0;
    });
}

TEST_CASE("reader_links: a FIFO as a chat file does not hang")
{
    World w;
    makeFifo(w.chatFile);
    SUBCASE("read")
    {
        CHECK_CHILD([&] {
            std::string error;
            auto project = Project::open(w.root, error);
            return project && project->transcript(kChat).empty() ? 0 : 1;
        });
    }
    SUBCASE("append")
    {
        CHECK_CHILD([&] {
            std::string error;
            auto project = Project::open(w.root, error);
            if (!project)
                return 1;
            return !project->appendMessage(kChat, message("hello"), error) && !error.empty() ? 0
                                                                                             : 2;
        });
    }
    SUBCASE("delete")
    {
        CHECK_CHILD([&] {
            std::string error;
            auto project = Project::open(w.root, error);
            if (!project)
                return 1;
            return project->removeTranscript(kChat, error) || !error.empty() ? 0 : 2;
        });
    }
}

TEST_CASE("reader_links: a FIFO at the old temporary name of a chat does not hang")
{
    World w;
    makeFifo(withSuffix(w.chatFile, ".tmp"));
    CHECK_CHILD([&] {
        std::string error;
        auto project = Project::open(w.root, error);
        if (!project || !project->appendMessage(kChat, message("hello"), error))
            return 1;
        return project->transcript(kChat).size() == 1 ? 0 : 2;
    });
}

TEST_CASE("reader_links: a FIFO at CLAUDE.md does not hang")
{
    World w;
    makeFifo(w.root / "CLAUDE.md");
    CHECK_CHILD([&] {
        std::string text;
        std::string error;
        if (loadInstructions(w.root, text, error) || error.empty())
            return 1;
        error.clear();
        return saveInstructions(w.root, "text\n", error) || !error.empty() ? 0 : 2;
    });
}

// ---------------------------------------------------------------------------
// Races and temporary names
// ---------------------------------------------------------------------------

TEST_CASE("reader_links: an append does not follow a link that appears at any moment")
{
    World w;
    writeFile(w.chatFile, chatLine("hello"));
    auto project = openOk(w.root);

    // Swaps the chat file between a regular file and a link, each in one step.
    std::atomic<bool> stop{false};
    std::thread swapper([&] {
        const fs::path next = w.tmp.path() / "next";
        std::error_code ec;
        while (!stop) {
            fs::create_symlink(w.outside / "rc", next, ec);
            fs::rename(next, w.chatFile, ec);
            { std::ofstream out(next, std::ios::binary); }
            fs::rename(next, w.chatFile, ec);
        }
    });
    const auto size = fs::file_size(w.outside / "rc");
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    bool followed = false;
    std::string error;
    while (!followed && std::chrono::steady_clock::now() < end) {
        project->appendMessage(kChat, message("$(touch x)"), error);
        std::error_code ec;
        followed = fs::file_size(w.outside / "rc", ec) != size;
    }
    stop = true;
    swapper.join();
    CHECK_FALSE(followed);
    CHECK(w.untouched());
}

#ifdef __linux__
TEST_CASE("reader_links: each write uses a new temporary name")
{
    constexpr int kSaves = 5;
    World w;
    auto project = openOk(w.root);
    auto store = HighlightStore::open(w.root);
    const int fd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    REQUIRE(fd >= 0);
    REQUIRE(inotify_add_watch(fd, w.reader.c_str(), IN_CREATE | IN_MOVED_TO) >= 0);
    bool saved = true;
    std::string error;
    for (int i = 0; i < kSaves; ++i) {
        saved = project->save(error) && saved;
        saved = store->add(kPdf, highlight("n" + std::to_string(i), "x"), error) && saved;
    }
    alignas(inotify_event) char buffer[16384];
    const ssize_t size = read(fd, buffer, sizeof buffer);
    close(fd);
    CHECK_MESSAGE(saved, error);
    REQUIRE(size > 0);

    std::set<std::string> created;
    int moved = 0;
    for (ssize_t at = 0; at < size;) {
        const auto* event = reinterpret_cast<const inotify_event*>(buffer + at);
        at += static_cast<ssize_t>(sizeof(inotify_event)) + event->len;
        const std::string name = event->len > 0 ? event->name : "";
        if (event->mask & IN_MOVED_TO)
            ++moved;
        else
            CHECK_MESSAGE(created.insert(name).second, "used twice: " << name);
    }
    CHECK(moved == 2 * kSaves); // still replaced in one step
    CHECK(created.count("project.json.tmp") == 0);
    CHECK(created.count("highlights.json.tmp") == 0);
}
#endif

// ---------------------------------------------------------------------------
// Failed writes and file modes
// ---------------------------------------------------------------------------

namespace {

// Limits the size of files this process writes, so a write fails part way as
// on a full disk. No doctest check may run meanwhile: its output counts too.
class FileSizeLimit
{
public:
    explicit FileSizeLimit(rlim_t bytes)
    {
        m_oldHandler = std::signal(SIGXFSZ, SIG_IGN);
        getrlimit(RLIMIT_FSIZE, &m_old);
        rlimit limit = m_old;
        limit.rlim_cur = bytes;
        setrlimit(RLIMIT_FSIZE, &limit);
    }
    ~FileSizeLimit()
    {
        setrlimit(RLIMIT_FSIZE, &m_old);
        std::signal(SIGXFSZ, m_oldHandler);
    }
    FileSizeLimit(const FileSizeLimit&) = delete;
    FileSizeLimit& operator=(const FileSizeLimit&) = delete;

private:
    rlimit m_old{};
    void (*m_oldHandler)(int) = nullptr;
};

} // namespace

TEST_CASE("reader_links: a write that fails part way keeps the text on disk")
{
    World w;
    const std::string big(200000, 'x');
    writeFile(w.root / "CLAUDE.md", "rules\n");
    auto project = openOk(w.root);
    auto store = HighlightStore::open(w.root);
    CHECK_WORKS(project->save(error));
    CHECK_WORKS(store->add(kPdf, highlight("n1", "first"), error));
    CHECK_WORKS(project->appendMessage(kChat, message("one"), error));
    CHECK_WORKS(project->appendMessage(kChat, message("two"), error));
    const auto before = snapshot(w.root);

    project->setOpenFile(big);
    bool saved = true;
    bool added = true;
    bool wrote = true;
    bool appended = true;
    std::string errors[4];
    {
        FileSizeLimit limit(20000);
        saved = project->save(errors[0]);
        added = store->add(kPdf, highlight("n2", big), errors[1]);
        wrote = saveInstructions(w.root, big, errors[2]);
        appended = project->appendMessage(kChat, message(big), errors[3]);
    }
    CHECK_FALSE(saved);
    CHECK_FALSE(added);
    CHECK_FALSE(wrote);
    CHECK_FALSE(appended);
    for (const std::string& error : errors)
        CHECK_FALSE(error.empty());

    // Only the chat may have grown, by a part of the line. No temporary file
    // is left.
    auto after = snapshot(w.root);
    const std::string chat = ".reader/chats/" + kChat + ".jsonl";
    CHECK(after[chat].starts_with(before.at(chat)));
    after[chat] = before.at(chat);
    CHECK((after == before));

    // The next message is readable again.
    CHECK_WORKS(project->appendMessage(kChat, message("three"), error));
    const auto shown = project->transcript(kChat);
    REQUIRE(shown.size() == 3);
    CHECK(shown[1].text == "two");
    CHECK(shown[2].text == "three");
}

TEST_CASE("reader_links: new files have the ordinary permissions")
{
    World w;
    writeFile(w.tmp.path() / "ordinary", "");
    const fs::perms ordinary = fs::status(w.tmp.path() / "ordinary").permissions();
    auto project = openOk(w.root);
    CHECK_WORKS(project->save(error));
    CHECK_WORKS(project->appendMessage(kChat, message("hello"), error));
    CHECK_WORKS(HighlightStore::open(w.root)->add(kPdf, highlight("n1", "x"), error));
    CHECK_WORKS(saveInstructions(w.root, "text\n", error));
    for (const fs::path& file :
         {w.projectFile, w.chatFile, w.highlightsFile, w.root / "CLAUDE.md"}) {
        INFO(file.filename().string());
        CHECK((fs::status(file).permissions() == ordinary));
    }
}

#endif
