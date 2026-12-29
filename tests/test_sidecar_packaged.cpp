// M8.2: SidecarClient::locateCommand() finds the sidecar in the packaged
// folder layout. Linux only.
//
// Choices where the spec is silent, each with its reason:
// - The layout is PREFIX/bin/agentic-reader and
//   PREFIX/lib/agentic-reader/reader-sidecar/reader-sidecar. The spec puts the
//   sidecar *folder* from M8.1 under /app/lib/agentic-reader/, and that folder
//   is named reader-sidecar and must stay whole (`_internal` sits beside the
//   executable).
// - PREFIX is whatever holds the app's bin folder, not a fixed /app, because
//   the spec resolves the sidecar from the app binary's location.
// - Order: READER_SIDECAR_CMD, then the file next to the app, then the
//   packaged folder. The first two win today and must keep doing so.
// - The returned path may contain "..". Only the file it names matters.
// - macOS (M8.4) and Windows (M8.3) have their own layouts and tests.
//
// The app's location comes from the running executable, so each case hard-links
// this test into a temporary PREFIX/bin and runs it there with --locate, which
// prints locateCommand(). This needs no test hook in the app.
#define DOCTEST_CONFIG_IMPLEMENT
#include <doctest/doctest.h>

#include "agent/SidecarClient.h"

#include <wx/init.h>
#include <wx/utils.h>

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>

namespace fs = std::filesystem;

namespace
{

struct Prefix
{
    fs::path dir;
    fs::path root;
    fs::path app;
    fs::path beside;
    fs::path packaged;

    Prefix()
    {
        wxUnsetEnv("READER_SIDECAR_CMD");
        dir = fs::temp_directory_path()
            / ("reader-packaged-test-" + std::to_string(wxGetProcessId()));
        fs::remove_all(dir);
        // The space checks that the command quotes the path.
        root = fs::canonical(fs::temp_directory_path()) / dir.filename() / "the prefix";
        app = root / "bin" / "agentic-reader";
        beside = root / "bin" / "reader-sidecar";
        packaged = root / "lib" / "agentic-reader" / "reader-sidecar" / "reader-sidecar";
        fs::create_directories(app.parent_path());
        const fs::path self = fs::read_symlink("/proc/self/exe");
        std::error_code ec;
        fs::create_hard_link(self, app, ec);
        if (ec) // another file system
            fs::copy_file(self, app);
    }

    ~Prefix()
    {
        wxUnsetEnv("READER_SIDECAR_CMD");
        std::error_code ec;
        fs::remove_all(dir, ec);
    }

    static void addExecutable(const fs::path& path)
    {
        fs::create_directories(path.parent_path());
        std::ofstream(path) << "#!/bin/sh\n";
        fs::permissions(path, fs::perms::owner_all);
    }

    // What locateCommand() returns inside an app that runs from this prefix.
    // The working directory is "/", so only the app's location can lead there.
    std::string locate() const
    {
        const std::string command = "cd / && \"" + app.string() + "\" --locate";
        FILE* pipe = popen(command.c_str(), "r");
        REQUIRE(pipe);
        std::string out;
        char buffer[512];
        while (const std::size_t n = fread(buffer, 1, sizeof buffer, pipe))
            out.append(buffer, n);
        REQUIRE(pclose(pipe) == 0);
        const auto begin = out.find('[');
        const auto end = out.rfind(']');
        REQUIRE(begin != std::string::npos);
        REQUIRE(end != std::string::npos);
        return out.substr(begin + 1, end - begin - 1);
    }

    // The file a quoted one-word command names.
    static fs::path quotedFile(const std::string& command)
    {
        CAPTURE(command);
        REQUIRE(command.size() > 2);
        REQUIRE(command.front() == '"');
        REQUIRE(command.back() == '"');
        const std::string path = command.substr(1, command.size() - 2);
        REQUIRE(path.find('"') == std::string::npos);
        return fs::weakly_canonical(path);
    }
};

} // namespace

TEST_CASE_FIXTURE(Prefix, "finds the sidecar in the packaged folder")
{
    addExecutable(packaged);
    CHECK(quotedFile(locate()) == packaged);
}

TEST_CASE_FIXTURE(Prefix, "READER_SIDECAR_CMD wins over the packaged folder")
{
    addExecutable(packaged);
    wxSetEnv("READER_SIDECAR_CMD", "python3 -m reader_sidecar");
    CHECK(locate() == "python3 -m reader_sidecar");

    // A blank value counts as unset, as today.
    wxSetEnv("READER_SIDECAR_CMD", "  ");
    CHECK(quotedFile(locate()) == packaged);
}

TEST_CASE_FIXTURE(Prefix, "a sidecar file next to the app wins over the packaged folder")
{
    addExecutable(packaged);
    addExecutable(beside);
    CHECK(quotedFile(locate()) == beside);
}

TEST_CASE_FIXTURE(Prefix, "a sidecar file next to the app is still found alone")
{
    addExecutable(beside);
    CHECK(quotedFile(locate()) == beside);
}

TEST_CASE_FIXTURE(Prefix, "a folder is never the command")
{
    // A folder named like the executable, next to the app and in the package.
    fs::create_directories(beside);
    fs::create_directories(packaged);
    CHECK(locate() == "");

    fs::remove(packaged);
    addExecutable(packaged);
    CHECK(quotedFile(locate()) == packaged);
}

TEST_CASE_FIXTURE(Prefix, "no sidecar gives an empty command")
{
    CHECK(locate() == "");
}

int main(int argc, char** argv)
{
    wxInitializer init;
    if (!init.IsOk())
        return 1;
    if (argc == 2 && std::string(argv[1]) == "--locate") {
        std::printf("[%s]\n", SidecarClient::locateCommand().utf8_string().c_str());
        return 0;
    }
    doctest::Context context(argc, argv);
    return context.run();
}
