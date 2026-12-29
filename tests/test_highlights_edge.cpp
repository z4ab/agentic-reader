// M17.3: implementer's tests for points the spec left open and the orchestrator
// decided. The spec tests are test_highlights.cpp and test_highlight_shape.cpp.
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>

#include "pdf/HighlightShape.h"
#include "pdf/Selection.h"
#include "pdf/TextLayer.h"
#include "project/Highlights.h"

#include <nlohmann/json.hpp>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace fs = std::filesystem;
using nlohmann::json;

namespace {

const std::string kPdf = "a.pdf";

// A temp project folder with an empty .reader/, removed at scope exit.
class TempProject
{
public:
    TempProject()
    {
        static std::atomic<int> counter{0};
        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        m_root = fs::temp_directory_path()
            / ("agentic-reader-test-highlights-edge-" + std::to_string(stamp) + "-"
               + std::to_string(counter++));
        fs::create_directories(m_root / ".reader");
    }
    ~TempProject()
    {
        std::error_code ec;
        fs::remove_all(m_root, ec);
    }
    TempProject(const TempProject&) = delete;
    TempProject& operator=(const TempProject&) = delete;

    const fs::path& root() const { return m_root; }
    fs::path file() const { return m_root / ".reader" / "highlights.json"; }

    void write(const std::string& content) const
    {
        std::ofstream out(file(), std::ios::binary | std::ios::trunc);
        out << content;
        out.close();
        REQUIRE(out.good());
    }
    static std::string read(const fs::path& path)
    {
        std::ifstream in(path, std::ios::binary);
        REQUIRE(in.good());
        return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    }
    // The contents of every file in .reader/ other than highlights.json.
    std::vector<std::string> otherFiles() const
    {
        std::vector<std::string> contents;
        for (const auto& entry : fs::directory_iterator(m_root / ".reader")) {
            if (entry.path() != file())
                contents.push_back(read(entry.path()));
        }
        return contents;
    }

private:
    fs::path m_root;
};

Highlight makeHighlight(const std::string& id)
{
    return {id, "2026-12-29T10:00:00Z", "words", "", {HighlightPart{0, {RectPts{1, 2, 3, 4}}}}};
}

json entryJson(const std::string& id, const std::string& note = "")
{
    return json::parse(R"({"created": "2026-12-29T10:00:00Z", "text": "words",
                           "parts": [{"page": 0, "rects": [[1, 2, 3, 4]]}]})")
        .patch(json::array({json{{"op", "add"}, {"path", "/id"}, {"value", id}},
                            json{{"op", "add"}, {"path", "/note"}, {"value", note}}}));
}

std::string fileText(const json& list)
{
    json j;
    j["version"] = 1;
    j["files"][kPdf] = list;
    return j.dump();
}

} // namespace

TEST_CASE("highlights edge: a mistyped version or files, or a number out of range, is corrupt")
{
    std::string text;
    SUBCASE("version is a string") { text = R"({"version": "1", "files": {}})"; }
    SUBCASE("version is a fraction") { text = R"({"version": 1.5, "files": {}})"; }
    SUBCASE("version is null") { text = R"({"version": null})"; }
    SUBCASE("files is an array") { text = R"({"version": 1, "files": []})"; }
    SUBCASE("files is null, without a version") { text = R"({"files": null})"; }
    SUBCASE("1e999") { text = R"({"version": 1, "files": {"a.pdf": [1e999]}})"; }

    const TempProject project;
    project.write(text);
    const auto store = HighlightStore::open(project.root());
    CHECK(store->warnings().size() == 1);
    CHECK_FALSE(store->readOnly());
    CHECK_FALSE(fs::exists(project.file()));
    CHECK(project.otherFiles() == std::vector<std::string>{text});

    std::string error;
    CHECK(store->add(kPdf, makeHighlight("a"), error));
    CHECK(project.otherFiles() == std::vector<std::string>{text});
}

TEST_CASE("highlights edge: a version beyond int64 is newer")
{
    const TempProject project;
    const std::string text = R"({"version": 18446744073709551615, "files": {}})";
    project.write(text);
    CHECK(HighlightStore::open(project.root())->readOnly());
    CHECK(TempProject::read(project.file()) == text);
}

TEST_CASE("highlights edge: an entry without parts or rects is skipped and kept")
{
    json bad = entryJson("bad");
    SUBCASE("parts") { bad["parts"] = json::array(); }
    SUBCASE("rects") { bad["parts"][0]["rects"] = json::array(); }

    const TempProject project;
    project.write(fileText(json::array({bad, entryJson("a")})));
    const auto store = HighlightStore::open(project.root());
    CHECK(store->warnings().size() == 1);
    REQUIRE(store->forFile(kPdf).size() == 1);
    CHECK(store->forFile(kPdf)[0].id == "a");
    std::string error;
    REQUIRE(store->setNote(kPdf, "a", "n", error));
    CHECK(json::parse(TempProject::read(project.file()))["files"][kPdf][0] == bad);
}

TEST_CASE("highlights edge: add refuses a highlight without parts or rects")
{
    Highlight bad = makeHighlight("a");
    SUBCASE("parts") { bad.parts.clear(); }
    SUBCASE("rects") { bad.parts[0].rects.clear(); }
    SUBCASE("rects of a second part") { bad.parts.push_back(HighlightPart{1, {}}); }

    const TempProject project;
    const auto store = HighlightStore::open(project.root());
    std::string error;
    CHECK_FALSE(store->add(kPdf, bad, error));
    CHECK_FALSE(error.empty());
    CHECK_FALSE(fs::exists(project.file()));
}

TEST_CASE("highlights edge: add to a PDF whose value is not a list is refused")
{
    json odd;
    SUBCASE("an object") { odd = json{{"later", 1}}; }
    SUBCASE("null") { odd = nullptr; }

    const TempProject project;
    const std::string text = fileText(odd);
    project.write(text);
    const auto store = HighlightStore::open(project.root());
    std::string error;
    CHECK_FALSE(store->add(kPdf, makeHighlight("a"), error));
    CHECK_FALSE(error.empty());
    CHECK(TempProject::read(project.file()) == text);
}

TEST_CASE("highlights edge: removing a highlight keeps its skipped twin, which is then shown")
{
    const TempProject project;
    const json twin = entryJson("a", "the twin");
    project.write(fileText(json::array({entryJson("a"), twin})));
    const auto store = HighlightStore::open(project.root());
    REQUIRE(store->forFile(kPdf).size() == 1);

    std::string error;
    REQUIRE(store->remove(kPdf, "a", error));
    CHECK(json::parse(TempProject::read(project.file()))["files"][kPdf] == json::array({twin}));
    // The open store shows what a reopened one does.
    REQUIRE(store->forFile(kPdf).size() == 1);
    CHECK(store->forFile(kPdf)[0].note == "the twin");
    const auto reopened = HighlightStore::open(project.root());
    CHECK(reopened->warnings().empty());
    REQUIRE(reopened->forFile(kPdf).size() == 1);
    CHECK(reopened->forFile(kPdf)[0].note == "the twin");

    REQUIRE(store->remove(kPdf, "a", error));
    CHECK(store->forFile(kPdf).empty());
}

TEST_CASE("highlight shape edge: hit is half-open")
{
    Highlight h = makeHighlight("a");
    h.parts = {HighlightPart{0, {RectPts{10, 20, 30, 10}}}};
    const std::vector<Highlight> list{h};
    CHECK(highlightshape::hit(list, 0, PointPts{10, 20}) == 0);
    CHECK(highlightshape::hit(list, 0, PointPts{40, 25}) == -1);
    CHECK(highlightshape::hit(list, 0, PointPts{20, 30}) == -1);
}

TEST_CASE("highlight shape edge: rectangles without a size are dropped")
{
    const auto box = [](double x, double y, double w, double h) {
        TextBox b;
        b.text = "w";
        b.bbox = RectPts{x, y, w, h};
        b.hasSpaceAfter = true;
        return b;
    };
    TextLayer layer;
    layer.setBoxes(0, {box(10, 100, 0, 10), box(10, 120, 20, 10), box(10, 140, 20, 0)});
    layer.setBoxes(1, {box(10, 100, 0, 10)});
    const auto parts = highlightshape::parts(Selection(TextPos{0, 0}, TextPos{1, 0}), layer);
    REQUIRE(parts.size() == 1);
    CHECK(parts[0].page == 0);
    REQUIRE(parts[0].rects.size() == 1);
    CHECK(parts[0].rects[0].y == 120);
}
