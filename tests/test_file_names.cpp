// M1.4: spec tests for project folders and PDFs with names in any language.
//
// Every case but the Windows ones runs on all three systems. The project folder and the PDFs
// have names with umlauts, Japanese and emoji. Paths are built from UTF-8 (char8_t), so they
// name the same file whatever the code page is.
//
// Test data (tests/data/, reached through the compile definition TEST_DATA_DIR):
//   sample.pdf     3 pages. "the" has 5 matches without Match case. "zebra" is on page index 0.
//   links.pdf      6 pages with an outline and links.
//   locked.pdf     sample.pdf with the user password "secret".
//   not-a-pdf.pdf  plain text.
//
// The manifest (spec 1):
//   - APP_MANIFEST_PATH is app/windows/agentic-reader.manifest, the file the spec names. Its
//     content is checked on every system.
//   - EXECUTABLES_LIST is a file that tests/CMakeLists.txt writes: the path of the app and of
//     every program built in tests/, one per line. On Windows the manifest is read back from
//     each of them, so it does not matter how it gets there. All of them must be built. Other
//     systems have no such resource to read.
//   - "What wxWidgets needs" is what is common to its own DPI-aware manifests: a dependency on
//     common controls 6.0.0.0 and dpiAware. Which kind of DPI awareness is left open.
//
// Names with half a surrogate pair (task notes). Windows allows them, and they have no UTF-8
// form. Choices where the spec is silent:
//   - No function may throw for one, and every text that comes back is valid UTF-8.
//   - The other PDFs of the folder are still listed. Whether such a PDF is listed or can be
//     opened is left open. If it cannot be opened, there is an error text.
//   - A project in a folder with such a name works.
//   - checkFileName() refuses a name that is not UTF-8, because Windows cannot create it.
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>

#include "agent/Protocol.h"
#include "chat/ChatList.h"
#include "chat/ReaderContext.h"
#include "pdf/OpenPdf.h"
#include "pdf/PdfDocument.h"
#include "pdf/PdfLinks.h"
#include "pdf/SearchWorker.h"
#include "project/Highlights.h"
#include "project/Instructions.h"
#include "project/LinkDownload.h"
#include "project/Project.h"
#include "project/ProjectTree.h"
#include "project/SafeFile.h"

#include <nlohmann/json.hpp>

#include <wx/event.h>
#include <wx/image.h>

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
#include <optional>
#include <regex>
#include <string>
#include <system_error>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#ifndef TEST_DATA_DIR
#error "TEST_DATA_DIR must be defined by tests/CMakeLists.txt"
#endif
#ifndef APP_MANIFEST_PATH
#error "APP_MANIFEST_PATH must be defined by tests/CMakeLists.txt"
#endif
#ifndef EXECUTABLES_LIST
#error "EXECUTABLES_LIST must be defined by tests/CMakeLists.txt"
#endif

namespace fs = std::filesystem;
using nlohmann::json;

namespace {

std::string utf8(const std::u8string& text)
{
    return std::string(text.begin(), text.end());
}

fs::path fromUtf8(const std::string& text)
{
    return fs::path(std::u8string(text.begin(), text.end()));
}

const std::string kFolder = utf8(u8"Prüfung 論文 📚");
const std::string kPaper = utf8(u8"ä 論文.pdf"); // the name in the spec
const std::string kUmlauts = utf8(u8"Größe für Übung.pdf");
const std::string kSubfolder = utf8(u8"資料 😀");
const std::string kLinksName = utf8(u8"リンク 🔗 ß.PDF");
const std::string kLinks = kSubfolder + "/" + kLinksName;
const std::string kText = utf8(u8"Größe, 論文 and 😀");

// Strict: no overlong forms, no surrogates, nothing above U+10FFFF.
bool isUtf8(const std::string& text)
{
    for (std::size_t i = 0; i < text.size();) {
        const auto lead = static_cast<unsigned char>(text[i]);
        const std::size_t size = lead < 0x80 ? 1
            : lead >= 0xC2 && lead <= 0xDF   ? 2
            : lead >= 0xE0 && lead <= 0xEF   ? 3
            : lead >= 0xF0 && lead <= 0xF4   ? 4
                                             : 0;
        if (size == 0 || i + size > text.size())
            return false;
        for (std::size_t k = 1; k < size; ++k) {
            if ((static_cast<unsigned char>(text[i + k]) & 0xC0) != 0x80)
                return false;
        }
        const auto second = size > 1 ? static_cast<unsigned char>(text[i + 1]) : 0;
        if ((lead == 0xE0 && second < 0xA0) || (lead == 0xED && second > 0x9F)
            || (lead == 0xF0 && second < 0x90) || (lead == 0xF4 && second > 0x8F))
            return false;
        i += size;
    }
    return true;
}

bool contains(const std::string& text, const std::string& part)
{
    return text.find(part) != std::string::npos;
}

fs::path dataFile(const char* name)
{
    return fs::path(TEST_DATA_DIR) / name;
}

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

class TempDir
{
public:
    TempDir()
    {
        static std::atomic<int> counter{0};
        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        m_path = fs::temp_directory_path()
            / ("agentic-reader-test-file-names-" + std::to_string(stamp) + "-"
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

// <tmp>/<kFolder> with three PDFs and nothing else.
struct Fixture
{
    TempDir tmp;
    fs::path root = tmp.path() / fromUtf8(kFolder);
    fs::path paper = root / fromUtf8(kPaper);
    fs::path umlauts = root / fromUtf8(kUmlauts);
    fs::path links = root / fromUtf8(kLinks);

    Fixture()
    {
        fs::create_directories(links.parent_path());
        fs::copy_file(dataFile("sample.pdf"), paper);
        fs::copy_file(dataFile("sample.pdf"), umlauts);
        fs::copy_file(dataFile("links.pdf"), links);
    }
};

std::unique_ptr<Project> openProject(const fs::path& root)
{
    std::string error;
    std::unique_ptr<Project> project = Project::open(root, error);
    REQUIRE_MESSAGE(project != nullptr, error);
    CHECK(project->warnings().empty());
    CHECK_FALSE(project->readOnly());
    return project;
}

Highlight makeHighlight(const std::string& id)
{
    return {id, "2026-10-12T10:00:00.123Z", kText, "", {{0, {RectPts{10, 20, 100, 12}}}}};
}

// Collects the results that a SearchWorker queues from its thread.
class CaptureSink : public wxEvtHandler
{
public:
    void QueueEvent(wxEvent* event) override
    {
        const std::unique_ptr<wxEvent> owned(event);
        auto* threadEvent = dynamic_cast<wxThreadEvent*>(event);
        if (!threadEvent || threadEvent->GetEventType() != EVT_SEARCH_RESULT)
            return;
        const auto result = threadEvent->GetPayload<SearchResult>();
        std::lock_guard lock(m_mutex);
        m_matches += result.matches.size();
        m_done = m_done || result.done;
        m_cv.notify_all();
    }

    // The number of matches, or nullopt when the search does not end.
    std::optional<std::size_t> waitDone()
    {
        std::unique_lock lock(m_mutex);
        if (!m_cv.wait_for(lock, std::chrono::seconds(60), [&] { return m_done; }))
            return std::nullopt;
        return m_matches;
    }

private:
    std::mutex m_mutex;
    std::condition_variable m_cv;
    std::size_t m_matches = 0;
    bool m_done = false;
};

std::optional<std::size_t> countMatches(const fs::path& pdf, const std::string& query)
{
    CaptureSink sink;
    SearchWorker worker(&sink, pdf);
    worker.start(query, false, 1);
    return sink.waitDone();
}

void checkSameOutline(const std::vector<OutlineEntry>& got, const std::vector<OutlineEntry>& want)
{
    REQUIRE(got.size() == want.size());
    for (std::size_t i = 0; i < got.size(); ++i) {
        CHECK(got[i].title == want[i].title);
        CHECK(got[i].uri == want[i].uri);
        CHECK(got[i].target.has_value() == want[i].target.has_value());
        checkSameOutline(got[i].children, want[i].children);
    }
}

// Spec 1. `text` is a manifest file or one read from a program, where the linker may have
// chosen other namespace prefixes.
void checkManifest(const std::string& raw)
{
    const std::string text = std::regex_replace(raw, std::regex("<!--[\\s\\S]*?-->"), "");

    CHECK_MESSAGE(std::regex_search(
                      text, std::regex("<([\\w.]+:)?activeCodePage\\b[^>]*>\\s*UTF-8\\s*</")),
                  "activeCodePage is not UTF-8");
    // Windows ignores the element outside this namespace.
    CHECK_MESSAGE(contains(text, "http://schemas.microsoft.com/SMI/2019/WindowsSettings"),
                  "no namespace of activeCodePage");

    bool commonControls = false;
    const std::regex identity("<([\\w.]+:)?assemblyIdentity\\b[^>]*>");
    for (std::sregex_iterator it(text.begin(), text.end(), identity), end; it != end; ++it) {
        const std::string element = it->str();
        commonControls = commonControls
            || (contains(element, "Microsoft.Windows.Common-Controls")
                && std::regex_search(element, std::regex("\\bversion=[\"']6\\.0\\.0\\.0[\"']")));
    }
    CHECK_MESSAGE(commonControls, "no dependency on common controls 6");

    CHECK_MESSAGE(std::regex_search(
                      text, std::regex("<([\\w.]+:)?dpiAware\\b[^>]*>\\s*true(/pm)?\\s*</",
                                       std::regex::icase)),
                  "dpiAware is not true");
}

} // namespace

// ---------------------------------------------------------------------------
// Spec 2: names are UTF-8

TEST_CASE("file_names: path.string() is UTF-8")
{
    CHECK(fromUtf8(kPaper).string() == kPaper);
    CHECK(fromUtf8(kLinks).generic_string() == kLinks);
    CHECK(fs::path(kLinks) == fromUtf8(kLinks));
}

// ---------------------------------------------------------------------------
// PDFs

TEST_CASE("file_names: a PDF opens, renders and has its text")
{
    const Fixture f;
    for (const fs::path& pdf : {f.paper, f.umlauts}) {
        std::string error;
        const auto doc = PdfDocument::open(pdf, {}, error);
        REQUIRE_MESSAGE(doc != nullptr, error);
        CHECK(doc->path() == pdf);
        CHECK(doc->pageCount() == 3);

        const wxImage image = doc->renderPage(0, 1.0);
        REQUIRE(image.IsOk());
        CHECK(image.GetWidth() == 612);
        CHECK(image.GetHeight() == 792);
        const unsigned char* rgb = image.GetData();
        CHECK(std::any_of(rgb, rgb + 612 * 792 * 3, [](unsigned char c) { return c < 128; }));

        const std::vector<TextBox> boxes = doc->textBoxes(0);
        CHECK(std::any_of(boxes.begin(), boxes.end(),
                          [](const TextBox& box) { return contains(box.text, "zebra"); }));
        CHECK(doc->search(0, "zebra", false).size() == 1);
    }
}

TEST_CASE("file_names: a PDF with a password opens")
{
    const Fixture f;
    const fs::path locked = f.root / fromUtf8(utf8(u8"geschützt 🔒.pdf"));
    fs::copy_file(dataFile("locked.pdf"), locked);
    int asked = 0;
    const OpenPdfResult result = openPdf(locked, [&](bool) {
        ++asked;
        return asked == 1 ? std::optional<std::string>("secret") : std::nullopt;
    });
    REQUIRE_MESSAGE(result.doc != nullptr, result.error);
    CHECK(asked == 1);
    CHECK(result.doc->pageCount() == 3);
}

TEST_CASE("file_names: open errors tell a missing file from a file that is no PDF")
{
    const Fixture f;
    std::string error;
    CHECK(PdfDocument::open(f.root / fromUtf8(utf8(u8"没有 ü.pdf")), {}, error) == nullptr);
    CHECK(error == "file not found");

    const fs::path text = f.root / fromUtf8(utf8(u8"kein PDF ö 文.pdf"));
    fs::copy_file(dataFile("not-a-pdf.pdf"), text);
    CHECK(PdfDocument::open(text, {}, error) == nullptr);
    CHECK(error == "not a PDF");
    CHECK(PdfLinks::open(text, {}) == nullptr);
}

TEST_CASE("file_names: the search of the find bar finds the text")
{
    const Fixture f;
    CHECK(countMatches(f.paper, "the") == std::optional<std::size_t>(5));
    CHECK(countMatches(f.umlauts, "zebra") == std::optional<std::size_t>(1));
}

TEST_CASE("file_names: a PDF has its outline and links")
{
    const Fixture f;
    const auto want = PdfLinks::open(dataFile("links.pdf"), {});
    REQUIRE(want != nullptr);
    const auto got = PdfLinks::open(f.links, {});
    REQUIRE(got != nullptr);

    REQUIRE_FALSE(want->outline().empty());
    checkSameOutline(got->outline(), want->outline());
    REQUIRE_FALSE(want->links(0).empty());
    CHECK(got->links(0).size() == want->links(0).size());
}

// ---------------------------------------------------------------------------
// The project folder

TEST_CASE("file_names: the project and its tree list the PDFs")
{
    const Fixture f;
    const auto project = openProject(f.root);
    CHECK(project->root() == f.root);

    // Sorted by their bytes.
    const std::vector<std::string> pdfs = project->pdfs();
    CHECK(pdfs == std::vector<std::string>{kUmlauts, kPaper, kLinks});
    for (const std::string& rel : pdfs)
        CHECK(fs::is_regular_file(f.root / fromUtf8(rel)));

    const std::vector<ProjectTreeNode> tree = buildProjectTree(f.root);
    REQUIRE(tree.size() == 3);
    CHECK(tree[0].folder);
    CHECK(tree[0].name == kSubfolder);
    CHECK(tree[0].rel == kSubfolder);
    REQUIRE(tree[0].children.size() == 1);
    CHECK_FALSE(tree[0].children[0].folder);
    CHECK(tree[0].children[0].name == kLinksName);
    CHECK(tree[0].children[0].rel == kLinks);
    CHECK(tree[1].name == kUmlauts);
    CHECK(tree[1].rel == kUmlauts);
    CHECK(tree[2].name == kPaper);
    CHECK(tree[2].rel == kPaper);

    const std::vector<fs::path> folders = projectFolders(f.root);
    CHECK(folders == std::vector<fs::path>{f.root, f.links.parent_path()});
    CHECK(findProjectRoot(f.links) == std::optional<fs::path>(f.root));
    CHECK(projectFolderFor(f.links, {}) == f.root);
}

TEST_CASE("file_names: highlights are stored under the PDF's name")
{
    const Fixture f;
    fs::create_directory(f.root / ".reader");
    std::string error;
    {
        const auto store = HighlightStore::open(f.root);
        CHECK(store->warnings().empty());
        REQUIRE_MESSAGE(store->add(kPaper, makeHighlight("h1"), error), error);
        REQUIRE_MESSAGE(store->add(kLinks, makeHighlight("h2"), error), error);
        REQUIRE_MESSAGE(store->setNote(kPaper, "h1", kText, error), error);
    }
    CHECK(contains(readFile(f.root / ".reader" / "highlights.json"), kPaper));

    const auto store = HighlightStore::open(f.root);
    CHECK(store->warnings().empty());
    REQUIRE(store->forFile(kPaper).size() == 1);
    CHECK(store->forFile(kPaper)[0].text == kText);
    CHECK(store->forFile(kPaper)[0].note == kText);
    REQUIRE(store->forFile(kLinks).size() == 1);
    REQUIRE_MESSAGE(store->remove(kLinks, "h2", error), error);
    CHECK(HighlightStore::open(f.root)->forFile(kLinks).empty());
}

TEST_CASE("file_names: the open file and reading positions come back")
{
    const Fixture f;
    std::string error;
    {
        const auto project = openProject(f.root);
        project->setOpenFile(kLinks);
        project->setFileState(kPaper, {2, "fit-width", LayoutMode::SinglePage});
        project->setFileState(kLinks, {4, "1.3", std::nullopt});
        REQUIRE_MESSAGE(project->save(error), error);
    }
    const json saved = json::parse(readFile(f.root / ".reader" / "project.json"));
    CHECK(saved["open_file"] == kLinks);
    CHECK(saved["files"].contains(kPaper));

    const auto project = openProject(f.root);
    CHECK(project->openFile() == kLinks);
    CHECK(project->fileStateFor(kPaper, 3).lastPage == 2);
    CHECK(project->fileStateFor(kPaper, 3).zoom == "fit-width");
    CHECK(project->fileStateFor(kLinks, 6).lastPage == 4);
}

TEST_CASE("file_names: a corrupt project.json is moved aside")
{
    const Fixture f;
    fs::create_directory(f.root / ".reader");
    writeFile(f.root / ".reader" / "project.json", "{ no json");
    std::string error;
    const auto project = Project::open(f.root, error);
    REQUIRE_MESSAGE(project != nullptr, error);
    CHECK_FALSE(project->readOnly());
    REQUIRE(project->warnings().size() == 1);
    CHECK(isUtf8(project->warnings()[0]));
    CHECK(project->pdfs().size() == 3);
}

TEST_CASE("file_names: chats are written, read and deleted")
{
    const Fixture f;
    std::string error;
    std::string id;
    {
        const auto project = openProject(f.root);
        ChatList chats(project.get());
        id = chats.create(error);
        REQUIRE_MESSAGE(error.empty(), error);
        REQUIRE_MESSAGE(chats.addUserMessage(id, kText, error), error);
        REQUIRE_MESSAGE(chats.addIncompleteReply(id, kText, error), error);
    }
    const fs::path file = f.root / ".reader" / "chats" / (id + ".jsonl");
    CHECK(fs::is_regular_file(file));

    const auto project = openProject(f.root);
    ChatList chats(project.get());
    REQUIRE(chats.find(id) != nullptr);
    CHECK(chats.find(id)->title == kText);
    const std::vector<ChatMessage> messages = chats.transcript(id);
    REQUIRE(messages.size() == 2);
    CHECK(messages[0].text == kText);
    CHECK(messages[1].text == kText);
    REQUIRE_MESSAGE(chats.remove(id, error), error);
    CHECK_FALSE(fs::exists(file));
}

TEST_CASE("file_names: instructions are written and read")
{
    const Fixture f;
    std::string error;
    std::string text = "old";
    CHECK(loadInstructions(f.root, text, error));
    CHECK(text.empty());
    REQUIRE_MESSAGE(saveInstructions(f.root, kText, error), error);
    CHECK(readFile(f.root / "CLAUDE.md") == kText);
    REQUIRE_MESSAGE(loadInstructions(f.root, text, error), error);
    CHECK(text == kText);
}

TEST_CASE("file_names: a download gets its name")
{
    const Fixture f;
    CHECK(fileNameFromUrl("https://example.org/%C3%A4%20%E8%AB%96%E6%96%87.pdf") == kPaper);
    CHECK_FALSE(checkFileName(kPaper, f.root).error.empty());
    CHECK(contains(checkFileName(kPaper, f.root).error, kPaper));

    const FileNameCheck check = checkFileName(utf8(u8"新しい ü 🎉"), f.root);
    CHECK(check.error.empty());
    CHECK(check.name == utf8(u8"新しい ü 🎉.pdf"));
    CHECK(looksLikePdf(f.paper));

    const fs::path part = f.root / fromUtf8(kPaper + ".part");
    fs::copy_file(f.paper, part);
    std::string error;
    REQUIRE_MESSAGE(safefile::moveNew(part, {f.root, fromUtf8(check.name)}, error), error);
    CHECK(fs::is_regular_file(f.root / fromUtf8(check.name)));
}

// ---------------------------------------------------------------------------
// Texts that hold a name

TEST_CASE("file_names: the sidecar gets the names in UTF-8")
{
    const Fixture f;
    readercontext::Snapshot view;
    view.file = f.links;
    view.currentPage = 0;
    view.pageCount = 6;
    const std::optional<protocol::Context> context = readercontext::build(view, true);
    REQUIRE(context.has_value());
    REQUIRE(context->file.has_value());
    CHECK(context->file->ends_with("/" + kFolder + "/" + kLinks));
    CHECK(fs::equivalent(fromUtf8(*context->file), f.links));

    protocol::Prompt prompt;
    prompt.chatId = "c1";
    prompt.text = kText;
    prompt.context = context;
    const std::string line = protocol::toJson(protocol::Inbound(prompt)).dump();
    CHECK(json::parse(line)["context"]["file"] == *context->file);

    CHECK(readercontext::chipLabel(view, true) == kLinksName + utf8(u8" · p. 1"));
}

TEST_CASE("file_names: errors name the path in UTF-8")
{
    const Fixture f;
    const std::string missingName = utf8(u8"fehlt ü 無 😀");
    const fs::path missing = f.root / fromUtf8(missingName);
    std::string error;

    CHECK(Project::open(missing, error) == nullptr);
    CHECK(contains(error, missingName));
    CHECK(isUtf8(error));

    CHECK(Project::open(f.paper, error) == nullptr);
    CHECK(contains(error, kPaper));

    CHECK_FALSE(saveInstructions(missing, "x", error));
    CHECK(contains(error, missingName));
    CHECK(isUtf8(error));

    // This one ends in a text of the system.
    fs::path real;
    CHECK_FALSE(safefile::resolveInside(missing, "a", real, error));
    CHECK(contains(error, missingName));
    CHECK(isUtf8(error));

    std::string text;
    CHECK(safefile::read({f.root, fromUtf8(kSubfolder)}, text, error)
          == safefile::ReadResult::Failed);
    CHECK(contains(error, kSubfolder));
    CHECK(isUtf8(error));
}

// ---------------------------------------------------------------------------
// Spec 1: the manifest

TEST_CASE("file_names: the manifest sets UTF-8 and keeps what wxWidgets needs")
{
    std::ifstream in(APP_MANIFEST_PATH, std::ios::binary);
    REQUIRE_MESSAGE(in.good(), "cannot read " << APP_MANIFEST_PATH);
    checkManifest(
        std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()));
}

TEST_CASE("file_names: the list of programs has the app and the tests")
{
    const std::string list = readFile(EXECUTABLES_LIST);
    for (const char* name : {"agentic-reader", "test_chat_list", "test_file_names", "test_smoke",
                             "test_usage_format"})
        CHECK_MESSAGE(contains(list, name), name);
}

#ifdef _WIN32

TEST_CASE("file_names: Windows runs this program with UTF-8 and DPI awareness")
{
    MESSAGE("active code page: " << GetACP());
    CHECK(GetACP() == 65001);
    CHECK(IsProcessDPIAware());
}

TEST_CASE("file_names: the app and every test program have the manifest")
{
    std::ifstream in(EXECUTABLES_LIST, std::ios::binary);
    REQUIRE(in.good());
    int programs = 0;
    for (std::string line; std::getline(in, line);) {
        while (!line.empty() && line.back() == '\r')
            line.pop_back();
        if (line.empty())
            continue;
        ++programs;
        CAPTURE(line);
        const HMODULE module =
            LoadLibraryExW(fromUtf8(line).c_str(), nullptr,
                           LOAD_LIBRARY_AS_DATAFILE | LOAD_LIBRARY_AS_IMAGE_RESOURCE);
        CHECK_MESSAGE(module != nullptr, "cannot load it. Build every target first");
        if (!module)
            continue;
        // Number 1 of type RT_MANIFEST is the one Windows reads when a program starts.
        const HRSRC found = FindResourceW(module, MAKEINTRESOURCEW(1), MAKEINTRESOURCEW(24));
        const HGLOBAL loaded = found ? LoadResource(module, found) : nullptr;
        const void* data = loaded ? LockResource(loaded) : nullptr;
        CHECK_MESSAGE(data != nullptr, "it has no manifest");
        if (data)
            checkManifest(
                std::string(static_cast<const char*>(data), SizeofResource(module, found)));
        FreeLibrary(module);
    }
    CHECK(programs > 30);
}

TEST_CASE("file_names: error texts of the system are UTF-8")
{
    // Only a Windows in another language has many texts outside ASCII.
    for (int code = 0; code < 16000; ++code) {
        const std::string text = std::system_category().message(code);
        if (!isUtf8(text))
            FAIL_CHECK("system error " << code);
    }
    for (int code = 0; code < 150; ++code) {
        if (!isUtf8(std::generic_category().message(code)))
            FAIL_CHECK("C library error " << code);
    }
}

// ---------------------------------------------------------------------------
// Half a surrogate pair

namespace {

// The first half of an emoji.
fs::path halfName(const wchar_t* before, const wchar_t* after)
{
    std::wstring name = before;
    name += static_cast<wchar_t>(0xD83D);
    name += after;
    return fs::path(name);
}

void checkTexts(const std::vector<ProjectTreeNode>& nodes)
{
    for (const ProjectTreeNode& node : nodes) {
        CHECK(isUtf8(node.name));
        CHECK(isUtf8(node.rel));
        checkTexts(node.children);
    }
}

} // namespace

TEST_CASE("file_names: a project lists its PDFs next to names with half a surrogate pair")
{
    const Fixture f;
    const fs::path folder = f.root / halfName(L"folder ", L"");
    fs::create_directory(folder);
    fs::copy_file(f.paper, f.root / halfName(L"a ", L".pdf"));
    fs::copy_file(f.paper, f.root / halfName(L"a.", L""));
    fs::copy_file(f.paper, folder / "b.pdf");

    std::unique_ptr<Project> project;
    std::string error;
    REQUIRE_NOTHROW(project = Project::open(f.root, error));
    REQUIRE(project != nullptr);

    std::vector<std::string> pdfs;
    REQUIRE_NOTHROW(pdfs = project->pdfs());
    for (const std::string& rel : {kUmlauts, kPaper, kLinks})
        CHECK(std::find(pdfs.begin(), pdfs.end(), rel) != pdfs.end());
    for (const std::string& rel : pdfs) {
        CHECK(isUtf8(rel));
        project->setOpenFile(rel);
        project->setFileState(rel, {1, "fit-width", std::nullopt});
    }
    bool saved = false;
    CHECK_NOTHROW(saved = project->save(error));
    CHECK_MESSAGE(saved, error);

    std::vector<ProjectTreeNode> tree;
    REQUIRE_NOTHROW(tree = buildProjectTree(f.root));
    checkTexts(tree);
    CHECK(std::any_of(tree.begin(), tree.end(),
                      [](const ProjectTreeNode& node) { return node.rel == kPaper; }));
    CHECK_NOTHROW(projectFolders(f.root));
    CHECK_NOTHROW(projectFolderFor(folder / "b.pdf", {}));
}

TEST_CASE("file_names: a PDF whose name has half a surrogate pair does not throw")
{
    const Fixture f;
    const fs::path pdf = f.root / halfName(L"a ", L".pdf");
    fs::copy_file(f.paper, pdf);

    std::string error;
    std::unique_ptr<PdfDocument> doc;
    CHECK_NOTHROW(doc = PdfDocument::open(pdf, {}, error));
    if (!doc)
        CHECK_FALSE(error.empty());
    CHECK(isUtf8(error));
    CHECK_NOTHROW(openPdf(pdf, [](bool) { return std::optional<std::string>(); }));
    CHECK_NOTHROW(PdfLinks::open(pdf, {}));
    // The document is opened on the worker's thread, where an exception ends the program.
    CHECK(countMatches(pdf, "the").has_value());
    CHECK_NOTHROW(looksLikePdf(pdf));

    readercontext::Snapshot view;
    view.file = pdf;
    view.currentPage = 0;
    std::string label;
    CHECK_NOTHROW(label = readercontext::chipLabel(view, true));
    CHECK(isUtf8(label));
    CHECK(contains(label, "p. 1"));
    protocol::Prompt prompt;
    prompt.chatId = "c1";
    CHECK_NOTHROW(prompt.context = readercontext::build(view, true));
    REQUIRE(prompt.context.has_value());
    // The sidecar gets no path that only looks like the real one.
    CHECK_FALSE(prompt.context->file.has_value());
    CHECK_NOTHROW(protocol::toJson(protocol::Inbound(prompt)).dump());
}

TEST_CASE("file_names: a project folder whose name has half a surrogate pair works")
{
    const TempDir tmp;
    const fs::path root = tmp.path() / halfName(L"project ", L"");
    fs::create_directory(root);
    fs::copy_file(dataFile("sample.pdf"), root / fromUtf8(kPaper));

    std::unique_ptr<Project> project;
    std::string error;
    REQUIRE_NOTHROW(project = Project::open(root, error));
    REQUIRE_MESSAGE(project != nullptr, error);
    CHECK(project->pdfs() == std::vector<std::string>{kPaper});
    CHECK_MESSAGE(project->save(error), error);

    ChatList chats(project.get());
    const std::string id = chats.create(error);
    CHECK_MESSAGE(chats.addUserMessage(id, kText, error), error);
    CHECK(project->transcript(id).size() == 1);
    CHECK_MESSAGE(HighlightStore::open(root)->add(kPaper, makeHighlight("h1"), error), error);
    CHECK_MESSAGE(saveInstructions(root, kText, error), error);
    std::string text;
    CHECK_MESSAGE(loadInstructions(root, text, error), error);
    CHECK(text == kText);
}

TEST_CASE("file_names: errors about half a surrogate pair are UTF-8")
{
    const Fixture f;
    const fs::path missing = f.root / halfName(L"missing ", L"");
    std::string error;

    std::unique_ptr<Project> project;
    CHECK_NOTHROW(project = Project::open(missing, error));
    CHECK(project == nullptr);
    CHECK_FALSE(error.empty());
    CHECK(isUtf8(error));

    const fs::path file = f.root / halfName(L"file ", L"");
    writeFile(file, "x");
    error.clear();
    CHECK_NOTHROW(project = Project::open(file, error));
    CHECK(project == nullptr);
    CHECK_FALSE(error.empty());
    CHECK(isUtf8(error));

    bool ok = true;
    error.clear();
    CHECK_NOTHROW(ok = saveInstructions(missing, "x", error));
    CHECK_FALSE(ok);
    CHECK_FALSE(error.empty());
    CHECK(isUtf8(error));

    ok = true;
    error.clear();
    fs::path real;
    CHECK_NOTHROW(ok = safefile::resolveInside(missing, "a", real, error));
    CHECK_FALSE(ok);
    CHECK_FALSE(error.empty());
    CHECK(isUtf8(error));

    ok = true;
    error.clear();
    CHECK_NOTHROW(ok = safefile::makeFolders({f.root, file.filename()}, error));
    CHECK_FALSE(ok);
    CHECK_FALSE(error.empty());
    CHECK(isUtf8(error));
}

TEST_CASE("file_names: a typed or linked name that is not UTF-8 is refused")
{
    const Fixture f;
    // Half a surrogate pair written like UTF-8, and a byte that is never UTF-8.
    for (const std::string& name : {std::string("a\xED\xA0\xBD.pdf"), std::string("a\xFF.pdf")}) {
        CHECK_FALSE(safefile::isPlainRelative(name));
        FileNameCheck check;
        CHECK_NOTHROW(check = checkFileName(name, f.root));
        CHECK(check.name.empty());
        CHECK_FALSE(check.error.empty());
        CHECK(isUtf8(check.error));
    }
    CHECK_NOTHROW(checkFileName(fileNameFromUrl("https://example.org/a%ED%A0%BD.pdf"), f.root));
}

#endif
