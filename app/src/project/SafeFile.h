#pragma once

#include <cstddef>
#include <filesystem>
#include <string>

// Reads and writes files in a project folder, which may come from someone
// else. A link planted there must not lead the app to a file outside it, and a
// FIFO or a device must not block it. No wx types, so tests can use these
// without a GUI. Error texts are UTF-8 and name the path.
//
// "Link" means a symlink and, on Windows, every reparse point that stands for
// another place, such as a junction. Placeholders of cloud folders are not
// links.
namespace safefile
{

// A file or folder below a trusted folder. `folder` may be reached through
// links. Every folder in `rel` must be a real one, else the functions below
// refuse to work.
struct Place
{
    std::filesystem::path folder;
    std::filesystem::path rel;

    std::filesystem::path path() const { return folder / rel; }
};

enum class Kind
{
    Missing,
    Regular,
    Folder,
    Link,
    Other,      // a FIFO, a device, a socket
    Unreadable, // the system does not say
};

// What is at `path` itself. A link is not followed.
Kind kindOf(const std::filesystem::path& path);

// True for a relative path without "..". False for text that is not UTF-8.
bool isPlainRelative(const std::string& rel);

// Follows every link in `rel`, a path below `root`, and sets `real` to where it
// leads. That need not exist. Returns false with `error` set when it is not
// inside `root` or cannot be resolved.
bool resolveInside(const std::filesystem::path& root, const std::filesystem::path& rel,
                   std::filesystem::path& real, std::string& error);

// Creates the folder `place` and those above it in `rel`, if missing.
bool makeFolders(const Place& place, std::string& error);

enum class ReadResult
{
    Ok,
    Missing,
    Failed, // `error` is set. Also for a link and anything but a regular file.
};

// Reads the file, at most `limit` bytes of it. `text` is empty unless Ok.
ReadResult read(const Place& place, std::string& text, std::string& error,
                std::size_t limit = std::string::npos);

// Replaces the file in one step, through a new file with an unpredictable name
// next to it. The file keeps its permissions. On failure it stays as it was and
// the temporary file is removed. `flush` waits until the text is on the disk.
bool replace(const Place& place, const std::string& content, std::string& error,
             bool flush = false);

// Appends `line` and a line end, on a line of its own when the file ends in a
// torn one. Creates the file if missing. A file with a second name (a hard
// link) is replaced by a copy, so the text under the other name stays.
bool appendLine(const Place& place, const std::string& line, std::string& error);

// Deletes the file, or the link itself. A missing file is not an error.
bool remove(const Place& place, std::string& error);

// Removes "<file>.tmp", the temporary file of earlier versions, unless it is a
// folder.
void removeOldTmp(const Place& place);

// Renames the file to "<file>.bak-<UTC time>", with a number when that is
// taken. `backupName` is the new file name.
bool moveAside(const Place& place, std::string& backupName, std::string& error);

// Gives the finished temporary file `tmp`, in the same file system, ordinary
// permissions and the name `place`, which must be free.
bool moveNew(const std::filesystem::path& tmp, const Place& place, std::string& error);

} // namespace safefile
