#include "project/SafeFile.h"

#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <ctime>
#include <deque>
#include <optional>
#include <random>
#include <system_error>
#include <utility>

#include <fcntl.h>
#include <sys/stat.h>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <io.h>
#else
#include <unistd.h>
#endif

namespace fs = std::filesystem;

namespace safefile
{
namespace
{
// As many links as Linux follows for one path.
constexpr int kMaxLinks = 40;
constexpr int kMaxTmpNames = 100;
constexpr std::size_t kChunk = 64 * 1024;

const char* const kNotRegular = "it is not a regular file";

std::string utf8(const fs::path& path)
{
    const std::u8string text = path.u8string();
    return std::string(text.begin(), text.end());
}

std::string failed(const char* action, const fs::path& path, const std::string& reason)
{
    return std::string("cannot ") + action + " " + utf8(path) + ": " + reason;
}

// Why the file system object cannot be used as a file. Empty when it can.
std::string whyNotFile(Kind kind)
{
    switch (kind) {
    case Kind::Missing:
    case Kind::Regular:
        return {};
    case Kind::Folder:
        return "it is a folder";
    case Kind::Link:
        return "it is a link";
    case Kind::Other:
        return kNotRegular;
    case Kind::Unreadable:
        break;
    }
    return "it cannot be accessed";
}

// ---------------------------------------------------------------------------
// The system calls. Both systems use C file descriptors.
// ---------------------------------------------------------------------------

enum class OpenMode
{
    Read,
    Append, // creates the file if missing
    CreateNew,
};

#ifdef _WIN32

using Permissions = int; // files inherit theirs from the folder
constexpr Permissions kNewFile = 0;

constexpr DWORD kShareAll = FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE;

std::string lastError()
{
    return std::system_category().message(static_cast<int>(GetLastError()));
}

std::string crtError()
{
    return std::generic_category().message(errno);
}

struct Attributes
{
    bool folder = false;
    bool reparse = false;
    bool link = false;
};

std::optional<Attributes> attributesOf(HANDLE handle)
{
    FILE_ATTRIBUTE_TAG_INFO tag{};
    if (GetFileInformationByHandleEx(handle, FileAttributeTagInfo, &tag, sizeof tag)) {
        const bool reparse = (tag.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
        return Attributes{(tag.FileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0, reparse,
                          reparse && IsReparseTagNameSurrogate(tag.ReparseTag)};
    }
    // Some file systems have no tags. A reparse point there may be a link.
    BY_HANDLE_FILE_INFORMATION info{};
    if (!GetFileInformationByHandle(handle, &info))
        return std::nullopt;
    const bool reparse = (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
    return Attributes{(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0, reparse, reparse};
}

HANDLE openHandle(const fs::path& path, OpenMode mode, DWORD flags)
{
    const DWORD access =
        mode == OpenMode::Read ? GENERIC_READ : DWORD{GENERIC_READ} | DWORD{GENERIC_WRITE};
    DWORD create = OPEN_EXISTING;
    if (mode == OpenMode::Append)
        create = OPEN_ALWAYS;
    else if (mode == OpenMode::CreateNew)
        create = CREATE_NEW;
    return CreateFileW(path.c_str(), access, kShareAll, nullptr, create,
                       FILE_ATTRIBUTE_NORMAL | flags, nullptr);
}

// Opens a regular file without following a link in the last component.
// Returns -1 with `error` set on failure. `taken` is set when CreateNew found
// something at `path`.
int openFile(const fs::path& path, OpenMode mode, Permissions /*permissions*/, std::string& error,
             bool* taken = nullptr)
{
    // With this flag the system opens a link itself, so it can be refused.
    HANDLE handle = openHandle(path, mode, FILE_FLAG_OPEN_REPARSE_POINT);
    if (handle == INVALID_HANDLE_VALUE) {
        const DWORD code = GetLastError();
        if (taken)
            *taken = code == ERROR_FILE_EXISTS || code == ERROR_ALREADY_EXISTS;
        SetLastError(code);
        error = lastError();
        return -1;
    }
    std::optional<Attributes> attributes = attributesOf(handle);
    if (attributes && attributes->reparse && !attributes->link) {
        // A cloud placeholder. Only an ordinary open loads its content.
        CloseHandle(handle);
        handle = openHandle(path, OpenMode::Read == mode ? mode : OpenMode::Append, 0);
        if (handle == INVALID_HANDLE_VALUE) {
            error = lastError();
            return -1;
        }
    }
    if (!attributes || attributes->link || attributes->folder
        || GetFileType(handle) != FILE_TYPE_DISK) {
        CloseHandle(handle);
        error = attributes && attributes->link ? whyNotFile(Kind::Link) : kNotRegular;
        return -1;
    }
    const int flags = _O_BINARY | _O_NOINHERIT
        | (mode == OpenMode::Read ? _O_RDONLY : _O_RDWR)
        | (mode == OpenMode::Append ? _O_APPEND : 0);
    const int fd = _open_osfhandle(reinterpret_cast<intptr_t>(handle), flags);
    if (fd < 0) {
        error = crtError();
        CloseHandle(handle);
    }
    return fd;
}

bool hasSecondName(int fd)
{
    BY_HANDLE_FILE_INFORMATION info{};
    return GetFileInformationByHandle(reinterpret_cast<HANDLE>(_get_osfhandle(fd)), &info)
        && info.nNumberOfLinks > 1;
}

std::int64_t readSome(int fd, char* data, std::size_t size)
{
    return _read(fd, data, static_cast<unsigned>(std::min(size, kChunk)));
}

std::int64_t writeSome(int fd, const char* data, std::size_t size)
{
    return _write(fd, data, static_cast<unsigned>(std::min(size, kChunk)));
}

std::int64_t seekTo(int fd, std::int64_t offset, int origin)
{
    return _lseeki64(fd, offset, origin);
}

bool closeFd(int fd)
{
    return _close(fd) == 0;
}

bool flushFd(int fd)
{
    return _commit(fd) == 0;
}

Permissions permissionsOf(const fs::path& /*path*/)
{
    return kNewFile;
}

void setPermissions(int /*fd*/, Permissions /*permissions*/) {}

#else

using Permissions = mode_t;
constexpr Permissions kNewFile = 0666; // less the umask

std::string crtError()
{
    return std::generic_category().message(errno);
}

// Opens a regular file without following a link in the last component.
// Returns -1 with `error` set on failure. `taken` is set when CreateNew found
// something at `path`.
int openFile(const fs::path& path, OpenMode mode, Permissions permissions, std::string& error,
             bool* taken = nullptr)
{
    // O_NONBLOCK, so that a FIFO put there after the check cannot block. It
    // changes nothing for a regular file.
    int flags = O_NOFOLLOW | O_NONBLOCK | O_NOCTTY | O_CLOEXEC;
    switch (mode) {
    case OpenMode::Read:
        flags |= O_RDONLY;
        break;
    case OpenMode::Append:
        flags |= O_RDWR | O_APPEND | O_CREAT;
        break;
    case OpenMode::CreateNew:
        flags |= O_WRONLY | O_CREAT | O_EXCL;
        break;
    }
    int fd = -1;
    do {
        fd = ::open(path.c_str(), flags, permissions);
    } while (fd < 0 && errno == EINTR);
    if (fd < 0) {
        if (taken)
            *taken = errno == EEXIST;
        error = crtError();
        return -1;
    }
    struct stat info{};
    if (fstat(fd, &info) != 0 || !S_ISREG(info.st_mode)) {
        ::close(fd);
        error = kNotRegular;
        return -1;
    }
    return fd;
}

bool hasSecondName(int fd)
{
    struct stat info{};
    return fstat(fd, &info) == 0 && info.st_nlink > 1;
}

std::int64_t readSome(int fd, char* data, std::size_t size)
{
    return ::read(fd, data, size);
}

std::int64_t writeSome(int fd, const char* data, std::size_t size)
{
    return ::write(fd, data, size);
}

std::int64_t seekTo(int fd, std::int64_t offset, int origin)
{
    return ::lseek(fd, static_cast<off_t>(offset), origin);
}

bool closeFd(int fd)
{
    return ::close(fd) == 0;
}

bool flushFd(int fd)
{
    return ::fsync(fd) == 0;
}

// Those of the file that is replaced, or the ordinary ones.
Permissions permissionsOf(const fs::path& path)
{
    struct stat info{};
    return lstat(path.c_str(), &info) == 0 && S_ISREG(info.st_mode) ? info.st_mode & 0777
                                                                    : kNewFile;
}

// open() took the umask off. A file system that cannot do this has no real
// permissions, and the file is not open to more users than the old one.
void setPermissions(int fd, Permissions permissions)
{
    (void)!fchmod(fd, permissions);
}

#endif

// Closes a descriptor that was not closed with close().
class Descriptor
{
public:
    explicit Descriptor(int fd)
        : m_fd(fd)
    {
    }
    ~Descriptor()
    {
        if (m_fd >= 0)
            closeFd(m_fd);
    }
    Descriptor(const Descriptor&) = delete;
    Descriptor& operator=(const Descriptor&) = delete;

    bool ok() const { return m_fd >= 0; }
    int get() const { return m_fd; }
    // False when the system reports a write that failed late.
    bool close() { return closeFd(std::exchange(m_fd, -1)); }

private:
    int m_fd;
};

bool readAll(int fd, std::string& text, std::size_t limit)
{
    std::string buffer(kChunk, '\0');
    while (text.size() < limit) {
        const std::int64_t count =
            readSome(fd, buffer.data(), std::min(buffer.size(), limit - text.size()));
        if (count < 0 && errno == EINTR)
            continue;
        if (count < 0)
            return false;
        if (count == 0)
            break;
        text.append(buffer, 0, static_cast<std::size_t>(count));
    }
    return true;
}

bool writeAll(int fd, const std::string& text)
{
    std::size_t done = 0;
    while (done < text.size()) {
        const std::int64_t count = writeSome(fd, text.data() + done, text.size() - done);
        if (count < 0 && errno == EINTR)
            continue;
        if (count <= 0)
            return false;
        done += static_cast<std::size_t>(count);
    }
    return true;
}

// ---------------------------------------------------------------------------

// Checks that every folder of `rel` below `folder` is a real one.
Kind checkFolders(const fs::path& folder, const fs::path& rel, fs::path& bad)
{
    bad = folder;
    for (const fs::path& part : rel) {
        bad /= part;
        const Kind kind = kindOf(bad);
        if (kind != Kind::Folder)
            return kind;
    }
    return Kind::Folder;
}

std::string whyNotFolder(Kind kind, const fs::path& bad)
{
    switch (kind) {
    case Kind::Missing:
        return utf8(bad) + " does not exist";
    case Kind::Link:
        return utf8(bad) + " is a link";
    case Kind::Unreadable:
        return utf8(bad) + " cannot be accessed";
    default:
        return utf8(bad) + " is not a folder";
    }
}

bool parentsOk(const Place& place, const char* action, std::string& error)
{
    fs::path bad;
    const Kind kind = checkFolders(place.folder, place.rel.parent_path(), bad);
    if (kind == Kind::Folder)
        return true;
    error = failed(action, place.path(), whyNotFolder(kind, bad));
    return false;
}

// UTC time as 20261008T155613Z, safe in a file name.
std::string fileTimestamp()
{
    const std::time_t now = std::time(nullptr);
    std::tm utc{};
#ifdef _WIN32
    gmtime_s(&utc, &now);
#else
    gmtime_r(&now, &utc);
#endif
    char buf[32];
    std::strftime(buf, sizeof buf, "%Y%m%dT%H%M%SZ", &utc);
    return buf;
}

fs::path withSuffix(fs::path path, const std::string& suffix)
{
    path += suffix;
    return path;
}

std::string randomSuffix()
{
    // Straight from the system, so earlier names do not tell the next one.
    std::random_device random;
    char buf[32];
    std::snprintf(buf, sizeof buf, ".%08x%08x.tmp", static_cast<unsigned>(random()),
                  static_cast<unsigned>(random()));
    return buf;
}

} // namespace

#ifdef _WIN32

Kind kindOf(const fs::path& path)
{
    const HANDLE handle =
        CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES, kShareAll, nullptr, OPEN_EXISTING,
                    FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (handle == INVALID_HANDLE_VALUE) {
        const DWORD code = GetLastError();
        return code == ERROR_FILE_NOT_FOUND || code == ERROR_PATH_NOT_FOUND ? Kind::Missing
                                                                            : Kind::Unreadable;
    }
    const bool disk = GetFileType(handle) == FILE_TYPE_DISK;
    const std::optional<Attributes> attributes = attributesOf(handle);
    CloseHandle(handle);
    if (!disk)
        return Kind::Other;
    if (!attributes)
        return Kind::Unreadable;
    if (attributes->link)
        return Kind::Link;
    return attributes->folder ? Kind::Folder : Kind::Regular;
}

#else

Kind kindOf(const fs::path& path)
{
    struct stat info{};
    if (lstat(path.c_str(), &info) != 0)
        return errno == ENOENT || errno == ENOTDIR ? Kind::Missing : Kind::Unreadable;
    if (S_ISLNK(info.st_mode))
        return Kind::Link;
    if (S_ISDIR(info.st_mode))
        return Kind::Folder;
    return S_ISREG(info.st_mode) ? Kind::Regular : Kind::Other;
}

#endif

bool isPlainRelative(const std::string& rel)
{
    // The system would cut the path at a zero byte.
    if (rel.empty() || rel.find('\0') != std::string::npos)
        return false;
    try {
        const fs::path path(std::u8string(rel.begin(), rel.end()));
        return !path.has_root_path()
            && std::none_of(path.begin(), path.end(),
                            [](const fs::path& part) { return part == ".."; });
    } catch (const std::system_error&) {
        // Windows cannot name a file with bytes that are not UTF-8.
        return false;
    }
}

bool resolveInside(const fs::path& root, const fs::path& rel, fs::path& real, std::string& error)
{
    std::error_code ec;
    const fs::path base = fs::canonical(root, ec);
    if (ec) {
        error = failed("open", root, ec.message());
        return false;
    }
    // Step by step, because the system calls that resolve a path stop at a
    // link to a missing file.
    fs::path at = base;
    std::deque<fs::path> parts(rel.begin(), rel.end());
    int links = 0;
    while (!parts.empty()) {
        const fs::path part = parts.front();
        parts.pop_front();
        if (part.empty() || part == ".")
            continue;
        if (part == "..") {
            at = at.parent_path();
            continue;
        }
        const fs::path next = at / part;
        const Kind kind = kindOf(next);
        if (kind == Kind::Unreadable) {
            error = failed("open", root / rel, whyNotFile(kind));
            return false;
        }
        if (kind != Kind::Link) {
            at = next;
            continue;
        }
        const fs::path target = fs::read_symlink(next, ec);
        if (ec || ++links > kMaxLinks) {
            error = failed("open", root / rel, ec ? ec.message() : "it has too many links");
            return false;
        }
        // A link to another computer. Looking there would already send it the
        // user's Windows login.
        const fs::path rootName = target.root_name();
        if (rootName.native().size() > 2 && rootName != base.root_name()) {
            error = failed("open", root / rel, "it is a link out of the project folder");
            return false;
        }
        if (target.has_root_path())
            at /= target.root_path();
        const fs::path rest = target.relative_path();
        parts.insert(parts.begin(), rest.begin(), rest.end());
    }
    // One spelling, for systems that have several for a path.
    at = fs::weakly_canonical(at, ec);
    const auto [baseEnd, atEnd] = std::mismatch(base.begin(), base.end(), at.begin(), at.end());
    if (ec || baseEnd != base.end() || atEnd == at.end()) {
        error = failed("open", root / rel, "it is a link out of the project folder");
        return false;
    }
    real = at;
    return true;
}

bool makeFolders(const Place& place, std::string& error)
{
    fs::path at = place.folder;
    for (const fs::path& part : place.rel) {
        at /= part;
        std::error_code ec;
        if (kindOf(at) == Kind::Missing)
            fs::create_directory(at, ec);
        if (ec) {
            error = failed("create", at, ec.message());
            return false;
        }
        if (const Kind kind = kindOf(at); kind != Kind::Folder) {
            error = whyNotFolder(kind, at);
            return false;
        }
    }
    return true;
}

ReadResult read(const Place& place, std::string& text, std::string& error, std::size_t limit)
{
    text.clear();
    const fs::path path = place.path();
    fs::path bad;
    const Kind folders = checkFolders(place.folder, place.rel.parent_path(), bad);
    if (folders == Kind::Missing)
        return ReadResult::Missing;
    if (folders != Kind::Folder) {
        error = failed("read", path, whyNotFolder(folders, bad));
        return ReadResult::Failed;
    }
    const Kind kind = kindOf(path);
    if (kind == Kind::Missing)
        return ReadResult::Missing;
    std::string reason = whyNotFile(kind);
    if (reason.empty()) {
        Descriptor file(openFile(path, OpenMode::Read, kNewFile, reason));
        if (file.ok()) {
            std::string content;
            if (readAll(file.get(), content, limit)) {
                text = std::move(content);
                return ReadResult::Ok;
            }
            reason = crtError();
        }
    }
    error = failed("read", path, reason);
    return ReadResult::Failed;
}

bool replace(const Place& place, const std::string& content, std::string& error, bool flush)
{
    const fs::path path = place.path();
    if (!parentsOk(place, "write", error))
        return false;
    if (const std::string reason = whyNotFile(kindOf(path)); !reason.empty()) {
        error = failed("write", path, reason);
        return false;
    }

    const Permissions permissions = permissionsOf(path);
    fs::path tmp;
    std::string reason;
    int fd = -1;
    bool taken = true;
    for (int i = 0; fd < 0 && taken && i < kMaxTmpNames; ++i) {
        tmp = withSuffix(path, randomSuffix());
        taken = false;
        fd = openFile(tmp, OpenMode::CreateNew, permissions, reason, &taken);
    }
    if (fd < 0) {
        error = failed("write", path, reason);
        return false;
    }

    // From here on `tmp` is a file this call made.
    std::error_code ec;
    {
        Descriptor file(fd);
        if (permissions != kNewFile)
            setPermissions(fd, permissions);
        const bool written = writeAll(fd, content) && (!flush || flushFd(fd));
        if (!written)
            reason = crtError();
        const bool closed = file.close();
        if (written && !closed)
            reason = crtError();
        if (!written || !closed) {
            error = failed("write", path, reason);
            fs::remove(tmp, ec);
            return false;
        }
    }
    // A link that appears at `path` now is replaced, not followed.
    fs::rename(tmp, path, ec);
    if (ec) {
        error = failed("replace", path, ec.message());
        fs::remove(tmp, ec);
        return false;
    }
    return true;
}

bool appendLine(const Place& place, const std::string& line, std::string& error)
{
    const fs::path path = place.path();
    if (!parentsOk(place, "write", error))
        return false;
    std::string reason = whyNotFile(kindOf(path));
    if (!reason.empty()) {
        error = failed("write", path, reason);
        return false;
    }
    Descriptor file(openFile(path, OpenMode::Append, kNewFile, reason));
    if (!file.ok()) {
        error = failed("write", path, reason);
        return false;
    }

    // A crash or a full disk can leave a last line without its end.
    const int fd = file.get();
    std::string text;
    const std::int64_t size = seekTo(fd, 0, SEEK_END);
    std::string last;
    if (size > 0 && (seekTo(fd, -1, SEEK_END) < 0 || !readAll(fd, last, 1))) {
        error = failed("read", path, crtError());
        return false;
    }
    if (!last.empty() && last != "\n")
        text = "\n";
    text += line + "\n";

    if (hasSecondName(fd)) {
        std::string old;
        if (seekTo(fd, 0, SEEK_SET) < 0 || !readAll(fd, old, std::string::npos)) {
            error = failed("read", path, crtError());
            return false;
        }
        file.close();
        // Flushed, because the old text goes with the old file.
        return replace(place, old + text, error, true);
    }

    const bool written = writeAll(fd, text);
    if (!written)
        reason = crtError();
    const bool closed = file.close();
    if (written && !closed)
        reason = crtError();
    if (!written || !closed) {
        error = failed("write", path, reason);
        return false;
    }
    return true;
}

bool remove(const Place& place, std::string& error)
{
    const fs::path path = place.path();
    fs::path bad;
    const Kind folders = checkFolders(place.folder, place.rel.parent_path(), bad);
    if (folders == Kind::Missing)
        return true;
    if (folders != Kind::Folder) {
        error = failed("delete", path, whyNotFolder(folders, bad));
        return false;
    }
    const Kind kind = kindOf(path);
    if (kind == Kind::Folder) {
        error = failed("delete", path, whyNotFile(kind));
        return false;
    }
    std::error_code ec;
    fs::remove(path, ec);
    if (ec) {
        error = failed("delete", path, ec.message());
        return false;
    }
    return true;
}

void removeOldTmp(const Place& place)
{
    std::string ignored;
    remove(Place{place.folder, withSuffix(place.rel, ".tmp")}, ignored);
}

bool moveAside(const Place& place, std::string& backupName, std::string& error)
{
    const fs::path path = place.path();
    if (!parentsOk(place, "move", error))
        return false;
    if (const std::string reason = whyNotFile(kindOf(path)); !reason.empty()) {
        error = failed("move", path, reason);
        return false;
    }
    const std::string suffix = ".bak-" + fileTimestamp();
    fs::path backup = withSuffix(path, suffix);
    for (int n = 1; kindOf(backup) != Kind::Missing; ++n) {
        if (n > kMaxTmpNames) {
            error = failed("move", path, "there are too many backups");
            return false;
        }
        backup = withSuffix(path, suffix + "-" + std::to_string(n));
    }
    std::error_code ec;
    fs::rename(path, backup, ec);
    if (ec) {
        error = failed("move", path, ec.message());
        return false;
    }
    backupName = utf8(backup.filename());
    return true;
}

bool moveNew(const fs::path& tmp, const Place& place, std::string& error)
{
    const fs::path path = place.path();
    if (!parentsOk(place, "write", error))
        return false;
    if (kindOf(path) != Kind::Missing) {
        error = failed("write", path, "it already exists");
        return false;
    }
    if (const Kind kind = kindOf(tmp); kind != Kind::Regular) {
        error = failed("read", tmp,
                       kind == Kind::Missing ? std::string("it does not exist")
                                             : whyNotFile(kind));
        return false;
    }
    std::error_code ec;
    // Before the rename, on a file of this app. Later the name may be a link.
    fs::permissions(tmp,
                    fs::perms::owner_read | fs::perms::owner_write | fs::perms::group_read
                        | fs::perms::others_read,
                    ec);
    fs::rename(tmp, path, ec);
    if (ec) {
        error = failed("write", path, ec.message());
        return false;
    }
    return true;
}

} // namespace safefile
