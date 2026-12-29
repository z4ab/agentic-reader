#include "project/Highlights.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <ctime>
#include <fstream>
#include <iterator>
#include <limits>
#include <optional>
#include <system_error>
#include <utility>

namespace fs = std::filesystem;
using nlohmann::json;

namespace {

constexpr const char* kReaderDir = ".reader";
constexpr const char* kHighlightsFile = "highlights.json";

bool readText(const fs::path& path, std::string& out)
{
    try {
        std::ifstream in(path, std::ios::binary);
        if (!in) {
            return false;
        }
        out.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
        return !in.bad();
    } catch (const std::ios_base::failure&) {
        // libstdc++ throws from the stream buffer, for example for a folder.
        return false;
    }
}

// Writes `content` to `path` through `path`.tmp and a rename.
bool writeAtomic(const fs::path& path, const std::string& content, std::string& error)
{
    fs::path tmp = path;
    tmp += ".tmp";
    std::error_code ec;
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        out << content;
        out.close();
        if (!out) {
            error = std::string("cannot write ") + kHighlightsFile;
            fs::remove(tmp, ec);
            return false;
        }
    }
    fs::rename(tmp, path, ec);
    if (ec) {
        error = std::string("cannot replace ") + kHighlightsFile + ": " + ec.message();
        fs::remove(tmp, ec);
        return false;
    }
    return true;
}

// UTC time as 20261008T155613Z, safe in a file name.
std::string fileTimestamp()
{
    const std::time_t now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
    std::tm utc{};
#ifdef _WIN32
    gmtime_s(&utc, &now);
#else
    gmtime_r(&now, &utc);
#endif
    char buf[32];
    std::strftime(buf, sizeof(buf), "%Y%m%dT%H%M%SZ", &utc);
    return buf;
}

bool isNewer(const json& version)
{
    // An unsigned value above the int64 range would turn negative in a cast.
    return version.is_number_unsigned() ? version.get<std::uint64_t>() > HighlightStore::kVersion
                                        : version.get<std::int64_t>() > HighlightStore::kVersion;
}

std::optional<RectPts> parseRect(const json& value)
{
    if (!value.is_array() || value.size() != 4) {
        return std::nullopt;
    }
    double n[4];
    for (std::size_t i = 0; i < 4; ++i) {
        if (!value[i].is_number()) {
            return std::nullopt;
        }
        n[i] = value[i].get<double>();
        if (!std::isfinite(n[i])) {
            return std::nullopt;
        }
    }
    if (n[2] <= 0 || n[3] <= 0) {
        return std::nullopt;
    }
    return RectPts{n[0], n[1], n[2], n[3]};
}

std::optional<HighlightPart> parsePart(const json& value)
{
    if (!value.is_object()) {
        return std::nullopt;
    }
    const auto page = value.find("page");
    const auto rects = value.find("rects");
    if (page == value.end() || !page->is_number_integer() || rects == value.end()
        || !rects->is_array() || rects->empty()) {
        return std::nullopt;
    }
    const auto number = page->get<std::int64_t>();
    if (number < 0 || number > std::numeric_limits<int>::max()) {
        return std::nullopt;
    }
    HighlightPart part{static_cast<int>(number), {}};
    for (const json& item : *rects) {
        const auto rect = parseRect(item);
        if (!rect) {
            return std::nullopt;
        }
        part.rects.push_back(*rect);
    }
    return part;
}

// The highlight of an entry, or nullopt when any known field is missing or bad.
std::optional<Highlight> parseEntry(const json& value)
{
    if (!value.is_object()) {
        return std::nullopt;
    }
    Highlight highlight;
    const std::pair<const char*, std::string*> texts[] = {{"id", &highlight.id},
                                                          {"created", &highlight.created},
                                                          {"text", &highlight.text},
                                                          {"note", &highlight.note}};
    for (const auto& [key, target] : texts) {
        const auto it = value.find(key);
        if (it == value.end() || !it->is_string()) {
            return std::nullopt;
        }
        *target = it->get<std::string>();
    }
    const auto parts = value.find("parts");
    if (parts == value.end() || !parts->is_array() || parts->empty()) {
        return std::nullopt;
    }
    for (const json& item : *parts) {
        auto part = parsePart(item);
        if (!part) {
            return std::nullopt;
        }
        highlight.parts.push_back(std::move(*part));
    }
    return highlight;
}

json toJson(const Highlight& highlight)
{
    json parts = json::array();
    for (const HighlightPart& part : highlight.parts) {
        json rects = json::array();
        for (const RectPts& r : part.rects) {
            rects.push_back(json::array({r.x, r.y, r.w, r.h}));
        }
        json item = json::object();
        item["page"] = part.page;
        item["rects"] = std::move(rects);
        parts.push_back(std::move(item));
    }
    json entry = json::object();
    entry["id"] = highlight.id;
    entry["created"] = highlight.created;
    entry["text"] = highlight.text;
    entry["note"] = highlight.note;
    entry["parts"] = std::move(parts);
    return entry;
}

} // namespace

HighlightStore::HighlightStore(fs::path root)
    : m_root(std::move(root))
{
}

std::unique_ptr<HighlightStore> HighlightStore::open(const fs::path& root)
{
    std::unique_ptr<HighlightStore> store(new HighlightStore(root));
    store->load();
    return store;
}

fs::path HighlightStore::filePath() const
{
    return m_root / kReaderDir / kHighlightsFile;
}

void HighlightStore::load()
{
    std::error_code ec;
    const bool exists = fs::exists(filePath(), ec);
    if (!exists && !ec) {
        return;
    }
    std::string text;
    if (ec || !readText(filePath(), text)) {
        // Read-only, so that a file that may be good is not replaced.
        m_readOnly = true;
        m_warnings.push_back("highlights.json cannot be read. Highlights are read-only.");
        return;
    }

    json j = json::parse(text, nullptr, false);
    if (!j.is_object() || (j.contains("version") && !j["version"].is_number_integer())) {
        moveAside();
        return;
    }
    const bool newer = j.contains("version") && isNewer(j["version"]);
    const bool filesOk = !j.contains("files") || j["files"].is_object();
    if (!newer && !filesOk) {
        moveAside();
        return;
    }
    if (newer) {
        m_readOnly = true;
        m_warnings.push_back("highlights.json has version " + j["version"].dump()
                             + ", newer than " + std::to_string(kVersion)
                             + ". Highlights are read-only.");
    }
    m_raw = std::move(j);
    if (!filesOk || !m_raw.contains("files")) {
        return;
    }
    for (const auto& [rel, list] : m_raw["files"].items()) {
        m_files[rel] = readList(rel, list, m_warnings);
    }
}

void HighlightStore::moveAside()
{
    const fs::path file = filePath();
    const std::string suffix = ".bak-" + fileTimestamp();
    fs::path backup = file;
    backup += suffix;
    std::error_code ec;
    for (int n = 1; fs::exists(backup, ec); ++n) {
        backup = file;
        backup += suffix + "-" + std::to_string(n);
    }
    fs::rename(file, backup, ec);
    if (ec) {
        m_readOnly = true;
        m_warnings.push_back("highlights.json is corrupt and cannot be moved aside ("
                             + ec.message() + "). Highlights are read-only.");
        return;
    }
    m_warnings.push_back("highlights.json was corrupt and moved to " + backup.filename().string()
                         + ". Started without highlights.");
}

HighlightStore::FileList HighlightStore::readList(const std::string& rel, const json& list,
                                                  std::vector<std::string>& warnings)
{
    FileList out;
    if (!list.is_array()) {
        warnings.push_back("The highlights of " + rel + " cannot be read and were skipped.");
        return out;
    }
    for (std::size_t i = 0; i < list.size(); ++i) {
        const std::string name = "Highlight " + std::to_string(i + 1) + " of " + rel;
        auto highlight = parseEntry(list[i]);
        if (!highlight) {
            warnings.push_back(name + " cannot be read and was skipped.");
            continue;
        }
        const bool duplicate =
            std::any_of(out.highlights.begin(), out.highlights.end(),
                        [&](const Highlight& other) { return other.id == highlight->id; });
        if (duplicate) {
            warnings.push_back(name + " has the id of another one and was skipped.");
            continue;
        }
        out.highlights.push_back(std::move(*highlight));
        out.rawIndex.push_back(i);
    }
    return out;
}

const std::vector<Highlight>& HighlightStore::forFile(const std::string& rel) const
{
    static const std::vector<Highlight> none;
    const auto it = m_files.find(rel);
    return it == m_files.end() ? none : it->second.highlights;
}

bool HighlightStore::checkWritable(std::string& error) const
{
    if (m_readOnly) {
        error = "highlights are read-only";
        return false;
    }
    return true;
}

bool HighlightStore::findRaw(const std::string& rel, const std::string& id, std::size_t& index,
                             std::string& error) const
{
    if (const auto it = m_files.find(rel); it != m_files.end()) {
        const FileList& list = it->second;
        for (std::size_t i = 0; i < list.highlights.size(); ++i) {
            if (list.highlights[i].id == id) {
                index = list.rawIndex[i];
                return true;
            }
        }
    }
    error = "unknown highlight: " + id;
    return false;
}

bool HighlightStore::add(const std::string& rel, const Highlight& highlight, std::string& error)
{
    if (!checkWritable(error)) {
        return false;
    }
    json entry = toJson(highlight);
    if (!parseEntry(entry)) {
        error = "the highlight has no valid area on a page";
        return false;
    }
    const std::vector<Highlight>& shown = forFile(rel);
    if (std::any_of(shown.begin(), shown.end(),
                    [&](const Highlight& other) { return other.id == highlight.id; })) {
        error = "the highlight already exists: " + highlight.id;
        return false;
    }

    json next = m_raw;
    json& files = next["files"];
    if (files.is_null()) {
        files = json::object();
    }
    json& list = files[rel];
    if (list.is_null() && !m_files.contains(rel)) {
        list = json::array();
    }
    if (!list.is_array()) {
        error = "the highlights of this file cannot be read, so none can be added";
        return false;
    }
    list.push_back(std::move(entry));
    return commit(rel, std::move(next), error);
}

bool HighlightStore::setNote(const std::string& rel, const std::string& id,
                             const std::string& note, std::string& error)
{
    std::size_t index = 0;
    if (!checkWritable(error) || !findRaw(rel, id, index, error)) {
        return false;
    }
    json next = m_raw;
    next["files"][rel][index]["note"] = note;
    return commit(rel, std::move(next), error);
}

bool HighlightStore::remove(const std::string& rel, const std::string& id, std::string& error)
{
    std::size_t index = 0;
    if (!checkWritable(error) || !findRaw(rel, id, index, error)) {
        return false;
    }
    json next = m_raw;
    json& files = next["files"];
    files[rel].erase(index);
    if (files[rel].empty()) {
        files.erase(rel);
    }
    return commit(rel, std::move(next), error);
}

bool HighlightStore::commit(const std::string& rel, json next, std::string& error)
{
    next["version"] = kVersion;
    std::string content;
    try {
        content = next.dump(2) + "\n";
    } catch (const json::exception&) {
        error = "the highlight has text that is not valid UTF-8";
        return false;
    }

    const fs::path file = filePath();
    std::error_code ec;
    fs::create_directories(file.parent_path(), ec);
    if (ec) {
        error = std::string("cannot create the folder ") + kReaderDir + ": " + ec.message();
        return false;
    }
    if (!writeAtomic(file, content, error)) {
        return false;
    }

    // Read back from the JSON, so that the store shows what a reopened one
    // would. The skipped entries were reported by open().
    m_raw = std::move(next);
    const json& files = m_raw["files"];
    if (const auto it = files.find(rel); it != files.end()) {
        std::vector<std::string> reported;
        m_files[rel] = readList(rel, *it, reported);
    } else {
        m_files.erase(rel);
    }
    return true;
}
