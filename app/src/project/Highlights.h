#pragma once

#include "pdf/PageLayout.h"

#include <nlohmann/json.hpp>

#include <cstddef>
#include <filesystem>
#include <map>
#include <memory>
#include <string>
#include <vector>

// The rectangles of a highlight on one page: 0-based page, page points.
struct HighlightPart
{
    int page = 0;
    std::vector<RectPts> rects;
};

// A marked passage. The caller sets `id` (chatlist::newChatId()) and `created`
// (chatlist::utcNow()). `text` is the marked text, `note` may be empty.
struct Highlight
{
    std::string id;
    std::string created;
    std::string text;
    std::string note;
    std::vector<HighlightPart> parts;
};

// The highlights of a project, kept in .reader/highlights.json. PDFs are never
// written.
//
// `rel` is a project-relative path with '/', as in Project::files(). Every
// change is written at once, to a "*.tmp" file that is renamed into place. The
// mutators return false and set `error` when nothing was changed: the store is
// read-only, the highlight is unknown or not valid, or the write failed.
class HighlightStore
{
public:
    static constexpr int kVersion = 1;

    // Never fails and never creates anything: problems are in warnings(). A
    // corrupt file is moved to highlights.json.bak-<timestamp>. A newer version,
    // or a file that cannot be read or moved, opens read-only.
    static std::unique_ptr<HighlightStore> open(const std::filesystem::path& root);

    HighlightStore(const HighlightStore&) = delete;
    HighlightStore& operator=(const HighlightStore&) = delete;

    // In file order, the newest last. Empty for an unknown `rel`. The reference
    // is valid until the next change.
    const std::vector<Highlight>& forFile(const std::string& rel) const;

    // Refuses what open() would skip: an id `rel` already has, no parts, a part
    // without rectangles, a negative page, a rectangle that is not finite with a
    // positive size, and text that is not UTF-8.
    bool add(const std::string& rel, const Highlight& highlight, std::string& error);
    bool setNote(const std::string& rel, const std::string& id, const std::string& note,
                 std::string& error);
    bool remove(const std::string& rel, const std::string& id, std::string& error);

    const std::vector<std::string>& warnings() const { return m_warnings; }
    bool readOnly() const { return m_readOnly; }

private:
    // The entries of one PDF that can be shown. rawIndex[i] is the place of
    // highlights[i] in the PDF's list in m_raw, which also has skipped entries.
    struct FileList
    {
        std::vector<Highlight> highlights;
        std::vector<std::size_t> rawIndex;
    };

    explicit HighlightStore(std::filesystem::path root);

    std::filesystem::path filePath() const;
    void load();
    void moveAside();
    static FileList readList(const std::string& rel, const nlohmann::json& list,
                             std::vector<std::string>& warnings);
    // Finds the place in m_raw of the shown highlight `id`.
    bool findRaw(const std::string& rel, const std::string& id, std::size_t& index,
                 std::string& error) const;
    bool checkWritable(std::string& error) const;
    // Writes `next` and, only when that worked, makes it the current state.
    bool commit(const std::string& rel, nlohmann::json next, std::string& error);

    std::filesystem::path m_root;
    std::map<std::string, FileList> m_files;
    std::vector<std::string> m_warnings;
    bool m_readOnly = false;

    // The whole file, so that a write keeps unknown fields and skipped entries.
    nlohmann::json m_raw = nlohmann::json::object();
};
