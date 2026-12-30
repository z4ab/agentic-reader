#include "project/Project.h"

#include "PathText.h"
#include "project/SafeFile.h"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cmath>
#include <sstream>
#include <stdexcept>
#include <system_error>
#include <utility>

namespace fs = std::filesystem;
using nlohmann::json;

namespace {

constexpr const char* kReaderDir = ".reader";
constexpr const char* kProjectFile = "project.json";
constexpr const char* kChatsDir = "chats";

bool hasPdfExtension(const fs::path& path)
{
    std::string ext = pathtext::toUtf8(path.extension());
    std::transform(ext.begin(), ext.end(), ext.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return ext == ".pdf";
}

safefile::Place projectPlace(const fs::path& root)
{
    return {root, fs::path(kReaderDir) / kProjectFile};
}

// `chatId` must be a valid one.
safefile::Place chatPlace(const fs::path& root, const std::string& chatId)
{
    return {root, fs::path(kReaderDir) / kChatsDir / (chatId + ".jsonl")};
}

// CON, NUL, COM1 and the like, in any letter case. Windows opens the device for
// such a name, also in a folder and with an extension.
bool isDeviceName(std::string name)
{
    std::transform(name.begin(), name.end(), name.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (name == "con" || name == "prn" || name == "aux" || name == "nul") {
        return true;
    }
    return name.size() == 4 && (name.starts_with("com") || name.starts_with("lpt"))
        && name[3] >= '0' && name[3] <= '9';
}

bool validChatId(const std::string& id)
{
    const bool plain = std::all_of(id.begin(), id.end(), [](unsigned char c) {
        return std::isalnum(c) || c == '-' || c == '_';
    });
    return !id.empty() && plain && !isDeviceName(id);
}

json emptyProjectJson()
{
    return json{{"version", Project::kVersion},
                {"open_file", nullptr},
                {"files", json::object()},
                {"chats", json::array()}};
}

constexpr const char* kZoomFitWidth = "fit-width";
constexpr const char* kZoomFitPage = "fit-page";
constexpr const char* kLayoutSingle = "single";
constexpr const char* kLayoutContinuous = "continuous";

// The layout of a "layout" value. Anything else reads as unset.
std::optional<LayoutMode> parseLayout(const json& value)
{
    if (!value.is_string()) {
        return std::nullopt;
    }
    const std::string text = value.get<std::string>();
    if (text == kLayoutSingle) {
        return LayoutMode::SinglePage;
    }
    if (text == kLayoutContinuous) {
        return LayoutMode::Continuous;
    }
    return std::nullopt;
}

} // namespace

std::string formatZoom(const SavedZoom& zoom)
{
    switch (zoom.kind) {
    case ZoomKind::None:
        return {};
    case ZoomKind::FitWidth:
        return kZoomFitWidth;
    case ZoomKind::FitPage:
        return kZoomFitPage;
    case ZoomKind::Custom:
        break;
    }
    // Rounded to a millionth, so steps like 1.0 + 3 * 0.1 are written "1.3".
    // std::to_chars ignores the locale.
    const double scale = std::round(zoom.scale * 1e6) / 1e6;
    char buf[64];
    const auto [end, ec] = std::to_chars(buf, buf + sizeof(buf), scale);
    if (ec != std::errc()) {
        return {};
    }
    return std::string(buf, end);
}

SavedZoom parseZoom(const std::string& text)
{
    if (text == kZoomFitWidth) {
        return {ZoomKind::FitWidth, 0.0};
    }
    if (text == kZoomFitPage) {
        return {ZoomKind::FitPage, 0.0};
    }
    double scale = 0.0;
    const char* end = text.data() + text.size();
    const auto [ptr, ec] = std::from_chars(text.data(), end, scale);
    if (text.empty() || ec != std::errc() || ptr != end || !std::isfinite(scale)
        || scale <= 0.0) {
        return {};
    }
    return {ZoomKind::Custom, scale};
}

Project::Project(fs::path root)
    : m_root(std::move(root))
{
}

std::unique_ptr<Project> Project::open(const fs::path& folder, std::string& error)
{
    std::error_code ec;
    if (!fs::exists(folder, ec)) {
        error = "folder not found: " + pathtext::toUtf8(folder);
        return nullptr;
    }
    if (!fs::is_directory(folder, ec)) {
        error = "not a folder: " + pathtext::toUtf8(folder);
        return nullptr;
    }
    if (!safefile::makeFolders({folder, kReaderDir}, error)) {
        return nullptr;
    }

    std::unique_ptr<Project> project(new Project(folder));
    project->load();
    return project;
}

void Project::load()
{
    const safefile::Place file = projectPlace(m_root);
    std::string text;
    std::string readError;
    switch (safefile::read(file, text, readError)) {
    case safefile::ReadResult::Missing:
        return;
    case safefile::ReadResult::Failed:
        m_readOnly = true;
        m_warnings.push_back("The project is read-only: " + readError + ".");
        return;
    case safefile::ReadResult::Ok:
        break;
    }

    // Text that is not JSON, a top level that is not an object, and known
    // fields of the wrong type all count as corrupt.
    try {
        const json j = json::parse(text);
        const bool shapeOk = j.is_object() && (!j.contains("files") || j["files"].is_object())
            && (!j.contains("chats") || j["chats"].is_array());
        if (!shapeOk) {
            throw std::invalid_argument("unexpected project.json shape");
        }

        const int version = j.value("version", kVersion);
        if (version > kVersion) {
            m_readOnly = true;
            m_warnings.push_back("project.json has version " + std::to_string(version)
                                 + ", newer than " + std::to_string(kVersion)
                                 + ". The project is read-only.");
        }

        std::string openFile;
        if (j.contains("open_file") && !j["open_file"].is_null()) {
            openFile = j["open_file"].get<std::string>();
            // The project may come from someone else.
            fs::path real;
            std::string ignored;
            if (!safefile::isPlainRelative(openFile)
                || !safefile::resolveInside(m_root, *pathtext::fromUtf8(openFile), real,
                                            ignored)) {
                openFile.clear();
            }
        }

        std::map<std::string, FileState> files;
        if (j.contains("files")) {
            for (const auto& [rel, entry] : j.at("files").items()) {
                FileState state{entry.value("last_page", 0), entry.value("zoom", "")};
                if (entry.contains("layout")) {
                    state.layout = parseLayout(entry["layout"]);
                }
                files[rel] = std::move(state);
            }
        }

        std::vector<ChatInfo> chats;
        if (j.contains("chats")) {
            for (const auto& entry : j.at("chats")) {
                ChatInfo chat;
                chat.id = entry.at("id").get<std::string>();
                chat.title = entry.value("title", "");
                if (entry.contains("session_id") && !entry["session_id"].is_null()) {
                    chat.sessionId = entry["session_id"].get<std::string>();
                }
                chat.created = entry.value("created", "");
                chat.updated = entry.value("updated", "");
                chats.push_back(std::move(chat));
            }
        }

        m_raw = j;
        m_openFile = std::move(openFile);
        m_files = std::move(files);
        m_chats = std::move(chats);
        return;
    } catch (const std::exception&) {
        // Falls through to recovery below.
    }

    m_readOnly = false;
    m_warnings.clear();
    m_raw = json::object();

    std::string backup;
    std::string error;
    if (!safefile::moveAside(file, backup, error)) {
        m_readOnly = true;
        m_warnings.push_back("project.json is corrupt and cannot be moved aside (" + error
                             + "). The project is read-only.");
        return;
    }

    safefile::removeOldTmp(file);
    if (!safefile::replace(file, emptyProjectJson().dump(2) + "\n", error)) {
        m_warnings.push_back("project.json was corrupt and moved to " + backup
                             + ". Writing a new one failed: " + error);
        return;
    }
    m_warnings.push_back("project.json was corrupt and moved to " + backup
                         + ". Started an empty project.");
}

std::vector<std::string> Project::pdfs() const
{
    std::vector<std::string> found;
    std::error_code ec;
    fs::recursive_directory_iterator it(m_root, fs::directory_options::skip_permission_denied, ec);
    for (const fs::recursive_directory_iterator end; !ec && it != end; it.increment(ec)) {
        const fs::directory_entry& entry = *it;
        std::error_code typeEc;
        if (entry.is_directory(typeEc)) {
            if (pathtext::toUtf8(entry.path().filename()).starts_with('.')) {
                it.disable_recursion_pending();
            }
            continue;
        }
        if (entry.is_regular_file(typeEc) && hasPdfExtension(entry.path())) {
            const fs::path rel = entry.path().lexically_relative(m_root);
            if (pathtext::isText(rel)) {
                found.push_back(pathtext::toGenericUtf8(rel));
            }
        }
    }
    std::sort(found.begin(), found.end());
    return found;
}

void Project::setOpenFile(const std::string& rel)
{
    m_openFile = pathtext::isUtf8(rel) ? rel : std::string();
}

void Project::setFileState(const std::string& rel, const FileState& state)
{
    if (pathtext::isUtf8(rel)) {
        m_files[rel] = state;
    }
}

FileState Project::fileStateFor(const std::string& rel, int pageCount) const
{
    const auto it = m_files.find(rel);
    if (it == m_files.end()) {
        return {};
    }
    FileState state = it->second;
    state.lastPage = std::clamp(state.lastPage, 0, std::max(pageCount - 1, 0));
    return state;
}

bool Project::save(std::string& error) const
{
    if (m_readOnly) {
        error = "project is read-only";
        return false;
    }

    json out = m_raw;
    out["version"] = kVersion;
    out["open_file"] = m_openFile.empty() ? json(nullptr) : json(m_openFile);

    const json* oldFiles =
        m_raw.contains("files") && m_raw["files"].is_object() ? &m_raw["files"] : nullptr;
    json files = json::object();
    for (const auto& [rel, state] : m_files) {
        json entry = json::object();
        if (oldFiles && oldFiles->contains(rel) && (*oldFiles)[rel].is_object()) {
            entry = (*oldFiles)[rel];
        }
        entry["last_page"] = state.lastPage;
        entry["zoom"] = state.zoom;
        if (state.layout) {
            entry["layout"] = *state.layout == LayoutMode::SinglePage ? kLayoutSingle
                                                                      : kLayoutContinuous;
        } else {
            entry.erase("layout");
        }
        files[rel] = std::move(entry);
    }
    out["files"] = std::move(files);

    json chats = json::array();
    for (const ChatInfo& chat : m_chats) {
        json entry = json::object();
        if (m_raw.contains("chats") && m_raw["chats"].is_array()) {
            for (const json& old : m_raw["chats"]) {
                if (old.is_object() && old.value("id", "") == chat.id) {
                    entry = old;
                    break;
                }
            }
        }
        entry["id"] = chat.id;
        entry["title"] = chat.title;
        entry["session_id"] = chat.sessionId ? json(*chat.sessionId) : json(nullptr);
        entry["created"] = chat.created;
        entry["updated"] = chat.updated;
        chats.push_back(std::move(entry));
    }
    out["chats"] = std::move(chats);

    const safefile::Place file = projectPlace(m_root);
    safefile::removeOldTmp(file);
    return safefile::replace(file, out.dump(2) + "\n", error);
}

bool Project::appendMessage(const std::string& chatId, const ChatMessage& message,
                            std::string& error) const
{
    if (m_readOnly) {
        error = "project is read-only";
        return false;
    }
    if (!validChatId(chatId)) {
        error = "invalid chat id: " + chatId;
        return false;
    }

    if (!safefile::makeFolders({m_root, fs::path(kReaderDir) / kChatsDir}, error)) {
        return false;
    }

    json line{{"role", message.role}, {"text", message.text}, {"ts", message.ts}};
    if (message.costUsd) {
        line["cost_usd"] = *message.costUsd;
    }
    if (message.incomplete) {
        line["incomplete"] = true;
    }

    // A plain append, so the cost of a message does not grow with the
    // transcript. A crash can leave a torn last line, which transcript()
    // skips: the next message starts on a line of its own.
    const safefile::Place file = chatPlace(m_root, chatId);
    // A stale .tmp from the copy-and-rename appends of earlier versions is
    // never part of the transcript.
    safefile::removeOldTmp(file);
    return safefile::appendLine(file, line.dump(), error);
}

bool Project::removeTranscript(const std::string& chatId, std::string& error) const
{
    if (m_readOnly) {
        error = "project is read-only";
        return false;
    }
    if (!validChatId(chatId)) {
        error = "invalid chat id: " + chatId;
        return false;
    }
    const safefile::Place file = chatPlace(m_root, chatId);
    safefile::removeOldTmp(file);
    return safefile::remove(file, error);
}

std::vector<ChatMessage> Project::transcript(const std::string& chatId) const
{
    std::vector<ChatMessage> messages;
    if (!validChatId(chatId)) {
        return messages;
    }
    std::string text;
    std::string ignored;
    if (safefile::read(chatPlace(m_root, chatId), text, ignored) != safefile::ReadResult::Ok) {
        return messages;
    }
    std::istringstream in(std::move(text));
    std::string line;
    while (std::getline(in, line)) {
        try {
            const json j = json::parse(line);
            if (!j.is_object()) {
                continue;
            }
            ChatMessage message;
            message.role = j.value("role", "");
            message.text = j.value("text", "");
            message.ts = j.value("ts", "");
            if (j.contains("cost_usd") && !j["cost_usd"].is_null()) {
                message.costUsd = j["cost_usd"].get<double>();
            }
            // Any other value than a boolean must not lose the message.
            if (const auto it = j.find("incomplete"); it != j.end() && it->is_boolean()) {
                message.incomplete = it->get<bool>();
            }
            messages.push_back(std::move(message));
        } catch (const json::exception&) {
            continue;
        }
    }
    return messages;
}
