// M1.4, spec items 4 and 5: file names that are not valid text. Windows allows half a surrogate
// pair in a name, Linux any bytes. test_file_names.cpp has the names that are valid.
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>

#include "PathText.h"
#include "chat/ReaderContext.h"
#include "pdf/PdfBytes.h"
#include "pdf/PdfDocument.h"
#include "pdf/PdfLinks.h"
#include "project/Highlights.h"
#include "project/Instructions.h"
#include "project/LinkDownload.h"
#include "project/Project.h"
#include "project/ProjectTree.h"
#include "project/SafeFile.h"

#include <nlohmann/json.hpp>

#include <wx/image.h>
#include <wx/string.h>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <system_error>
#include <vector>

#ifdef __linux__
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace fs = std::filesystem;

namespace
{

const std::string kMark = "\xEF\xBF\xBD"; // U+FFFD
const std::string kValid = "\xC3\xA4 \xE8\xAB\x96\xE6\x96\x87 \xF0\x9F\x98\x80.pdf";

// "<before>?<after>" with one part that is not valid text. `other` gives another name that reads
// the same.
fs::path badName(const std::string& before, const std::string& after, bool other = false)
{
#ifdef _WIN32
    std::wstring name(before.begin(), before.end());
    name += static_cast<wchar_t>(other ? 0xD83E : 0xD83D);
    name.append(after.begin(), after.end());
    return fs::path(name);
#else
    return fs::path(before + (other ? "\xFE" : "\xFF") + after);
#endif
}

struct Fixture
{
    fs::path root = fs::temp_directory_path()
        / ("agentic-reader-test-invalid-names-"
           + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::path bad = root / badName("a ", ".pdf");

    Fixture()
    {
        fs::create_directories(root);
        fs::copy_file(fs::path(TEST_DATA_DIR) / "sample.pdf", root / "good.pdf");
        fs::copy_file(fs::path(TEST_DATA_DIR) / "links.pdf", bad);
    }
    ~Fixture()
    {
        std::error_code ec;
        fs::remove_all(root, ec);
    }
};

nlohmann::json savedProject(const fs::path& root)
{
    std::ifstream in(root / ".reader" / "project.json", std::ios::binary);
    return nlohmann::json::parse(in);
}

Highlight makeHighlight()
{
    return {"h1", "2026-10-12T10:00:00.123Z", "text", "", {{0, {RectPts{10, 20, 100, 12}}}}};
}

} // namespace

TEST_CASE("file_names_invalid: what is UTF-8")
{
    using pathtext::isUtf8;
    CHECK(isUtf8(""));
    CHECK(isUtf8(kValid));
    CHECK(isUtf8("\xED\x9F\xBF\xEE\x80\x80\xF4\x8F\xBF\xBF"));
    for (const char* text : {"\x80", "\xC0\xAF", "\xC1\x81", "\xE0\x9F\xBF", "\xED\xA0\xBD",
                             "\xF0\x8F\xBF\xBF", "\xF4\x90\x80\x80", "\xF5\x80\x80\x80", "\xFF",
                             "a\xC3", "a\xE8\xAB", "\xF0\x9F\x98", "\xC3z"})
        CHECK_FALSE(isUtf8(text));
}

TEST_CASE("file_names_invalid: names of Windows in UTF-8")
{
    using pathtext::utf16ToUtf8;
    CHECK(utf16ToUtf8(u"ä 論文 😀.pdf") == kValid);
    CHECK(utf16ToUtf8(u"\u007F\u0080\u07FF\u0800\uFFFF") == "\x7F\xC2\x80\xDF\xBF\xE0\xA0\x80\xEF\xBF\xBF");
    const char16_t last[] = {0xDBFF, 0xDFFF, 0};
    CHECK(utf16ToUtf8(last) == "\xF4\x8F\xBF\xBF");
    const char16_t high[] = {u'a', 0xD83D, u'b', 0};
    CHECK(utf16ToUtf8(high) == "a" + kMark + "b");
    const char16_t end[] = {u'a', 0xD83D, 0};
    CHECK(utf16ToUtf8(end) == "a" + kMark);
    const char16_t swapped[] = {0xDE00, 0xD83D, 0};
    CHECK(utf16ToUtf8(swapped) == kMark + kMark);
    const char16_t twice[] = {0xD83D, 0xD83D, 0xDE00, 0};
    CHECK(utf16ToUtf8(twice) == kMark + "\xF0\x9F\x98\x80");
}

TEST_CASE("file_names_invalid: paths as text and back")
{
    const auto valid = pathtext::fromUtf8(kValid);
    REQUIRE(valid.has_value());
    CHECK(pathtext::isText(*valid));
    CHECK(pathtext::toUtf8(*valid) == kValid);
    CHECK(pathtext::toGenericUtf8("a" / *valid) == "a/" + kValid);
    CHECK(pathtext::toWx(*valid) == wxString::FromUTF8(kValid));
    CHECK(pathtext::fromWx(wxString::FromUTF8(kValid)) == *valid);
    CHECK(pathtext::toLabel(*valid) == wxString::FromUTF8(kValid));
    // A name may have the replacement character itself.
    CHECK(pathtext::isText(*pathtext::fromUtf8(kMark)));

    const fs::path bad = badName("a ", ".pdf");
    CHECK_FALSE(pathtext::isText(bad));
    CHECK(pathtext::toUtf8(bad) == "a " + kMark + ".pdf");
    CHECK(pathtext::toLabel(bad) == wxString::FromUTF8("a " + kMark + ".pdf"));
    CHECK(pathtext::fromWx(pathtext::toWx(bad)) == bad);
    CHECK_FALSE(pathtext::fromUtf8("a \xFF.pdf").has_value());
    CHECK_FALSE(safefile::isPlainRelative("a \xFF.pdf"));
}

TEST_CASE("file_names_invalid: the PDF opens and can be read")
{
    const Fixture f;
    std::string error;
    const auto doc = PdfDocument::open(f.bad, {}, error);
    REQUIRE_MESSAGE(doc != nullptr, error);
    CHECK(doc->path() == f.bad);
    CHECK(doc->pageCount() == 6);
    CHECK(doc->renderPage(0, 1.0).IsOk());
    CHECK_FALSE(doc->textBoxes(0).empty());
    const auto links = PdfLinks::open(f.bad, {});
    REQUIRE(links != nullptr);
    CHECK_FALSE(links->outline().empty());
    CHECK_FALSE(links->links(0).empty());

    fs::copy_file(fs::path(TEST_DATA_DIR) / "locked.pdf", f.root / badName("locked ", ".pdf"));
    CHECK(PdfDocument::open(f.root / badName("locked ", ".pdf"), {}, error) == nullptr);
    CHECK(error == "password required");
    CHECK(PdfDocument::open(f.root / badName("locked ", ".pdf"), "secret", error) != nullptr);

    std::ofstream(f.root / badName("empty ", ".pdf")).close();
    CHECK(PdfDocument::open(f.root / badName("empty ", ".pdf"), {}, error) == nullptr);
    CHECK(error == "not a PDF");
    CHECK(PdfLinks::open(f.root / badName("empty ", ".pdf"), {}) == nullptr);
}

TEST_CASE("file_names_invalid: a PDF that is too large is refused")
{
    const Fixture f;
    fs::resize_file(f.bad, kMaxPdfBytes + 1);
    std::string error;
    CHECK(PdfDocument::open(f.bad, {}, error) == nullptr);
    CHECK(error.find("at most 256 MB") != std::string::npos);
    CHECK(PdfLinks::open(f.bad, {}) == nullptr);
}

#ifdef __linux__
TEST_CASE("file_names_invalid: too little memory for a PDF is an error")
{
    const Fixture f;
    fs::resize_file(f.bad, kMaxPdfBytes);
    const pid_t child = fork();
    REQUIRE(child >= 0);
    if (child == 0) {
        // What the program has now and 64 MB more.
        std::size_t pages = 0;
        std::ifstream("/proc/self/statm") >> pages;
        const rlim_t bytes = pages * static_cast<std::size_t>(sysconf(_SC_PAGESIZE)) + (64 << 20);
        const rlimit limit{bytes, bytes};
        if (setrlimit(RLIMIT_AS, &limit) != 0)
            _exit(2);
        std::string error;
        const bool refused = !PdfDocument::open(f.bad, {}, error) && error == "not enough memory"
            && !PdfLinks::open(f.bad, {});
        _exit(refused ? 0 : 1);
    }
    int status = -1;
    REQUIRE(waitpid(child, &status, 0) == child);
    CHECK(WIFEXITED(status));
    CHECK(WEXITSTATUS(status) == 0);
}
#endif

TEST_CASE("file_names_invalid: the tree shows the names and finds the files")
{
    const Fixture f;
    const fs::path folder = f.root / badName("folder ", "");
    fs::create_directory(folder);
    fs::copy_file(f.bad, folder / badName("a ", ".pdf"));
    fs::copy_file(f.bad, f.root / badName("a ", ".pdf", true));

    const std::vector<ProjectTreeNode> tree = buildProjectTree(f.root);
    REQUIRE(tree.size() == 4);
    CHECK(tree[0].folder);
    CHECK(tree[0].name == "folder " + kMark);
    CHECK(tree[0].path == folder.filename());
    REQUIRE(tree[0].children.size() == 1);
    CHECK(tree[0].children[0].rel == "folder " + kMark + "/a " + kMark + ".pdf");
    CHECK(fs::is_regular_file(f.root / tree[0].children[0].path));
    CHECK(tree[1].name == "a " + kMark + ".pdf");
    CHECK(tree[2].name == tree[1].name);
    CHECK(tree[1].path < tree[2].path); // always in the same order
    for (const ProjectTreeNode& node : tree)
        CHECK(fs::exists(f.root / node.path));
    CHECK(projectFolders(f.root).size() == 2);
}

TEST_CASE("file_names_invalid: nothing is kept for the PDF and the rest is saved")
{
    const Fixture f;
    std::string error;
    const auto project = Project::open(f.root, error);
    REQUIRE_MESSAGE(project != nullptr, error);
    CHECK(project->pdfs() == std::vector<std::string>{"good.pdf"});

    project->setFileState("good.pdf", {2, "fit-width", {}});
    project->setFileState("a \xFF.pdf", {1, "fit-width", {}});
    project->setOpenFile("a \xFF.pdf");
    REQUIRE_MESSAGE(project->save(error), error);
    const nlohmann::json saved = savedProject(f.root);
    CHECK(saved["open_file"].is_null());
    CHECK(saved["files"].size() == 1);
    CHECK(saved["files"]["good.pdf"]["last_page"] == 2);

    const auto store = HighlightStore::open(f.root);
    CHECK_FALSE(store->add("a \xFF.pdf", makeHighlight(), error));
    CHECK(pathtext::isUtf8(error));
    CHECK_FALSE(error.empty());
    CHECK_MESSAGE(store->add("good.pdf", makeHighlight(), error), error);
}

TEST_CASE("file_names_invalid: a project folder works")
{
    const Fixture f;
    const fs::path root = f.root / badName("project ", "");
    fs::create_directory(root);
    fs::copy_file(f.root / "good.pdf", root / "good.pdf");
    std::string error;
    const auto project = Project::open(root, error);
    REQUIRE_MESSAGE(project != nullptr, error);
    project->setOpenFile("good.pdf");
    REQUIRE_MESSAGE(project->save(error), error);
    CHECK(savedProject(root)["open_file"] == "good.pdf");
    CHECK_MESSAGE(saveInstructions(root, "x", error), error);
}

TEST_CASE("file_names_invalid: texts about the names are UTF-8")
{
    const Fixture f;
    std::string error;
    const std::string shown = "a " + kMark + ".pdf";

    CHECK(Project::open(f.bad, error) == nullptr);
    CHECK(error.ends_with(shown));
    CHECK_FALSE(saveInstructions(f.bad, "x", error));
    CHECK(error.find(shown) != std::string::npos);
    CHECK(pathtext::isUtf8(error));
    CHECK_FALSE(safefile::makeFolders({f.root, f.bad.filename()}, error));
    CHECK(error.find(shown) != std::string::npos);
    CHECK(pathtext::isUtf8(error));
    CHECK_FALSE(checkFileName("a \xFF.pdf", f.root).error.empty());
    CHECK(pathtext::isUtf8(checkFileName("a \xFF.pdf", f.root).error));

    readercontext::Snapshot view;
    view.file = f.bad;
    view.currentPage = 0;
    CHECK(readercontext::chipLabel(view, true).starts_with(shown));
    const auto context = readercontext::build(view, true);
    REQUIRE(context.has_value());
    // The shown text could be the path of another file.
    CHECK_FALSE(context->file.has_value());
    CHECK(context->page == 1);
    CHECK_FALSE(readercontext::namesFile(view));
    view.file = f.root / "good.pdf";
    CHECK(readercontext::namesFile(view));
}
