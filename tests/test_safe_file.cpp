// M6.6: what test_reader_links.cpp leaves open. Implementer-owned. Links need a
// privilege on Windows, so those cases are POSIX only.
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>

#include "project/Instructions.h"
#include "project/Project.h"
#include "project/SafeFile.h"

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <system_error>

namespace fs = std::filesystem;
using safefile::Kind;
using safefile::ReadResult;

namespace {

class TempDir
{
public:
    TempDir()
    {
        static std::atomic<int> counter{0};
        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        m_path = fs::temp_directory_path()
            / ("agentic-reader-test-safe-file-" + std::to_string(stamp) + "-"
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

} // namespace

TEST_CASE("safe_file: replace, append, read and remove a file")
{
    TempDir tmp;
    const safefile::Place file{tmp.path(), fs::path("a") / "b" / "file"};
    std::string text;
    std::string error;
    CHECK(safefile::read(file, text, error) == ReadResult::Missing);
    CHECK(safefile::remove(file, error));
    CHECK_FALSE(safefile::replace(file, "x", error));
    CHECK_FALSE(error.empty());

    REQUIRE(safefile::makeFolders({tmp.path(), fs::path("a") / "b"}, error));
    // Line ends and bytes stay as they are, also on Windows.
    const std::string binary("a\r\nb\n\x1a\0c", 8);
    REQUIRE(safefile::replace(file, binary, error));
    CHECK(safefile::read(file, text, error) == ReadResult::Ok);
    CHECK(text == binary);
    CHECK(safefile::read(file, text, error, 3) == ReadResult::Ok);
    CHECK(text == binary.substr(0, 3));

    REQUIRE(safefile::appendLine(file, "one", error));
    REQUIRE(safefile::appendLine(file, "two", error));
    CHECK(readFile(file.path()) == binary + "\none\ntwo\n");

    REQUIRE(safefile::remove(file, error));
    CHECK(safefile::kindOf(file.path()) == Kind::Missing);
    REQUIRE(safefile::appendLine(file, "new", error));
    CHECK(readFile(file.path()) == "new\n");
}

TEST_CASE("safe_file: a file larger than one read is kept whole")
{
    TempDir tmp;
    const safefile::Place file{tmp.path(), "file"};
    std::string big;
    for (int i = 0; i < 40000; ++i)
        big += std::to_string(i) + "\n";
    std::string text;
    std::string error;
    REQUIRE(safefile::replace(file, big, error));
    CHECK(safefile::read(file, text, error) == ReadResult::Ok);
    CHECK((text == big));
}

TEST_CASE("safe_file: moveAside does not take a used name")
{
    TempDir tmp;
    const safefile::Place file{tmp.path(), "file"};
    std::string error;
    for (const char* text : {"1", "2", "3"}) {
        writeFile(file.path(), text);
        std::string name;
        REQUIRE(safefile::moveAside(file, name, error));
        CHECK(readFile(tmp.path() / name) == text);
    }
    CHECK(std::distance(fs::directory_iterator(tmp.path()), {}) == 3);
}

TEST_CASE("safe_file: moveNew does not replace a file")
{
    TempDir tmp;
    std::string error;
    writeFile(tmp.path() / "tmp", "new");
    writeFile(tmp.path() / "taken", "old");
    CHECK_FALSE(safefile::moveNew(tmp.path() / "tmp", {tmp.path(), "taken"}, error));
    CHECK(readFile(tmp.path() / "taken") == "old");
    CHECK(safefile::moveNew(tmp.path() / "tmp", {tmp.path(), "free"}, error));
    CHECK(readFile(tmp.path() / "free") == "new");
    CHECK_FALSE(safefile::moveNew(tmp.path() / "tmp", {tmp.path(), "other"}, error));
}

TEST_CASE("safe_file: plain relative paths")
{
    for (const char* rel : {"a.pdf", "a/b.pdf", "..a.pdf", "a../b..pdf"})
        CHECK_MESSAGE(safefile::isPlainRelative(rel), rel);
    for (const char* rel : {"", "/a.pdf", "../a.pdf", "a/../b.pdf", "a/.."})
        CHECK_FALSE_MESSAGE(safefile::isPlainRelative(rel), rel);
    CHECK_FALSE(safefile::isPlainRelative(std::string("a\0b", 3)));
#ifdef _WIN32
    for (const char* rel : {"C:a.pdf", "C:\\a.pdf", "\\a.pdf", "\\\\host\\share\\a.pdf", "a\\..\\b"})
        CHECK_FALSE_MESSAGE(safefile::isPlainRelative(rel), rel);
#endif
}

TEST_CASE("safe_file: chat ids that name a Windows device are refused")
{
    TempDir tmp;
    std::string error;
    auto project = Project::open(tmp.path(), error);
    REQUIRE(project);
    const ChatMessage message{"user", "hello", "t", std::nullopt};
    for (const char* id : {"CON", "nul", "Aux", "PRN", "COM1", "com9", "LPT1"}) {
        INFO(id);
        error.clear();
        CHECK_FALSE(project->appendMessage(id, message, error));
        CHECK_FALSE(error.empty());
        CHECK_FALSE(project->removeTranscript(id, error));
        CHECK(project->transcript(id).empty());
    }
    for (const char* id : {"CONS", "COM", "COM10", "COMA", "null", "c-1"})
        CHECK_MESSAGE(project->appendMessage(id, message, error), id);
}

#ifndef _WIN32

TEST_CASE("safe_file: a chat with a second name goes on in a copy")
{
    TempDir tmp;
    std::string error;
    const fs::path root = tmp.path() / "proj";
    fs::create_directories(root / ".reader" / "chats");
    const fs::path chat = root / ".reader" / "chats" / "c1.jsonl";
    const fs::path backup = tmp.path() / "backup";
    const std::string old = R"({"role":"user","text":"old","ts":"t"})";
    writeFile(backup, old); // without a line end
    const fs::perms mode = fs::perms::owner_read | fs::perms::owner_write;
    fs::permissions(backup, mode);
    fs::create_hard_link(backup, chat);

    auto project = Project::open(root, error);
    REQUIRE(project);
    REQUIRE(project->appendMessage("c1", {"user", "one", "t", std::nullopt}, error));
    REQUIRE(project->appendMessage("c1", {"user", "two", "t", std::nullopt}, error));
    CHECK(readFile(backup) == old);
    const auto shown = project->transcript("c1");
    REQUIRE(shown.size() == 3);
    CHECK(shown[0].text == "old");
    CHECK(shown[2].text == "two");
    CHECK((fs::status(chat).permissions() == mode));
    CHECK(fs::hard_link_count(chat) == 1);
}

TEST_CASE("safe_file: links are followed only inside the folder")
{
    TempDir tmp;
    const fs::path root = tmp.path() / "proj";
    fs::create_directories(root / "docs");
    fs::create_directories(tmp.path() / "proj2");
    writeFile(root / "docs" / "rules.md", "rules\n");
    const fs::path link = root / "CLAUDE.md";
    std::string text;
    std::string error;
    bool inside = true;
    SUBCASE("a chain of links")
    {
        fs::create_symlink("docs/a.md", link);
        fs::create_symlink("../b.md", root / "docs" / "a.md");
        fs::create_symlink(root / "docs" / "rules.md", root / "b.md");
    }
    SUBCASE("a linked folder")
    {
        fs::create_symlink("docs", root / "more");
        fs::create_symlink("more/rules.md", link);
    }
    SUBCASE("out and back in") { fs::create_symlink("../proj/docs/rules.md", link); }
    SUBCASE("a folder whose name starts the same")
    {
        writeFile(tmp.path() / "proj2" / "x", "SECRET\n");
        fs::create_symlink("../proj2/x", link);
        inside = false;
    }
    SUBCASE("a loop")
    {
        fs::create_symlink("CLAUDE.md", link);
        inside = false;
    }
    SUBCASE("the project folder itself")
    {
        fs::create_symlink(".", link);
        inside = false;
    }
    CHECK(loadInstructions(root, text, error) == inside);
    CHECK(text == (inside ? "rules\n" : ""));
    CHECK(error.empty() == inside);
    CHECK(saveInstructions(root, "new\n", error) == inside);
    CHECK(fs::is_symlink(link));
    CHECK(readFile(root / "docs" / "rules.md") == (inside ? "new\n" : "rules\n"));
}

TEST_CASE("safe_file: open_file with .. is ignored also when it stays inside")
{
    // "sub" leads to a/b, so sub/../x.pdf is a/x.pdf for the system but x.pdf
    // after normalising the text, and that one leads out.
    TempDir tmp;
    const fs::path root = tmp.path() / "proj";
    fs::create_directories(root / ".reader");
    fs::create_directories(root / "a" / "b");
    writeFile(root / "a" / "x.pdf", "%PDF-1.4\n");
    writeFile(tmp.path() / "secret.pdf", "%PDF-1.4\n");
    fs::create_symlink("a/b", root / "sub");
    fs::create_symlink("../secret.pdf", root / "x.pdf");
    writeFile(root / ".reader" / "project.json", R"({"version":1,"open_file":"sub/../x.pdf"})");
    std::string error;
    auto project = Project::open(root, error);
    REQUIRE(project);
    CHECK(project->openFile().empty());
    CHECK(project->warnings().empty());
}

#endif
