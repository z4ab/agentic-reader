// M8.3: SidecarClient::locateCommand() finds the packaged sidecar folder beside
// the app. Windows and macOS only; Linux has its own layout (M8.2).
//
// Layouts:
//   Windows  APP\agentic-reader.exe
//            APP\reader-sidecar\reader-sidecar.exe   packaged
//            APP\reader-sidecar.exe                  the older place
//   macOS    X.app/Contents/MacOS/agentic-reader
//            X.app/Contents/Resources/reader-sidecar/reader-sidecar   packaged
//            X.app/Contents/Resources/reader-sidecar                  the older place
//
// Choices where the spec is silent, each with its reason:
// - Order: READER_SIDECAR_CMD, then the older place, then the packaged folder.
//   The first two win today, and the spec says "also looks in". On macOS the
//   two places share one name, so they cannot both exist.
// - Paths are compared as files, because the temporary folder may be a short name
//   (RUNNER~1) or a link.
//
// The app's location comes from the running executable, so each case copies this
// test into a temporary layout and runs it there with --locate, which prints
// locateCommand(). This needs no test hook in the app.
#define DOCTEST_CONFIG_IMPLEMENT
#include <doctest/doctest.h>

#include "agent/SidecarClient.h"

#include <wx/init.h>
#include <wx/stdpaths.h>
#include <wx/utils.h>

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>

namespace fs = std::filesystem;

namespace
{

#ifdef _WIN32
const std::string kExe = ".exe";
#else
const std::string kExe;
#endif

struct Layout
{
    fs::path dir;
    fs::path app;
    fs::path beside;
    fs::path packaged;
    wxString oldPath;

    Layout()
    {
        wxUnsetEnv("READER_SIDECAR_CMD");
        const fs::path self(wxStandardPaths::Get().GetExecutablePath().ToStdWstring());
        dir = fs::temp_directory_path() / ("reader-beside-test-" + std::to_string(wxGetProcessId()));
        fs::remove_all(dir);
        // The space checks that the command quotes the path.
#ifdef __APPLE__
        const fs::path contents = dir / "The Reader.app" / "Contents";
        const fs::path resources = contents / "Resources";
        app = contents / "MacOS" / "agentic-reader";
        fs::create_directories(resources);
        std::ofstream(contents / "Info.plist")
            << "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
               "<plist version=\"1.0\"><dict>"
               "<key>CFBundleExecutable</key><string>agentic-reader</string>"
               "<key>CFBundleIdentifier</key><string>test.reader-beside</string>"
               "<key>CFBundlePackageType</key><string>APPL</string>"
               "</dict></plist>\n";
#else
        const fs::path resources = dir / "The Reader";
        app = resources / ("agentic-reader" + kExe);
#endif
        beside = resources / ("reader-sidecar" + kExe);
        packaged = resources / "reader-sidecar" / ("reader-sidecar" + kExe);
        fs::create_directories(app.parent_path());
        fs::copy_file(self, app);

        // On Windows the copy still needs the DLLs that lie beside this test.
        wxGetEnv("PATH", &oldPath);
#ifdef _WIN32
        wxSetEnv("PATH", wxString(self.parent_path().wstring()) + ";" + oldPath);
#endif
    }

    ~Layout()
    {
        wxUnsetEnv("READER_SIDECAR_CMD");
        wxSetEnv("PATH", oldPath);
        std::error_code ec;
        fs::remove_all(dir, ec);
    }

    static void addExecutable(const fs::path& path)
    {
        fs::create_directories(path.parent_path());
        std::ofstream(path) << "#!/bin/sh\n";
        fs::permissions(path, fs::perms::owner_all);
    }

    // What locateCommand() returns inside an app that runs from this layout.
    // The working directory is the root, so only the app's location can lead there.
    std::string locate() const
    {
        wxExecuteEnv env;
        env.cwd = wxString(dir.root_path().wstring());
        wxArrayString out, err;
        const wxString command = "\"" + wxString(app.wstring()) + "\" --locate";
        const long code = wxExecute(command, out, err, wxEXEC_SYNC | wxEXEC_BLOCK, &env);
        REQUIRE(code == 0);
        for (const wxString& line : out)
            if (line.StartsWith("[") && line.EndsWith("]"))
                return line.Mid(1, line.length() - 2).utf8_string();
        FAIL("no --locate output");
        return {};
    }

    // Whether `command` is the one quoted word that names `expected`.
    static bool runs(const std::string& command, const fs::path& expected)
    {
        if (command.size() < 3 || command.front() != '"' || command.back() != '"')
            return false;
        const std::string path = command.substr(1, command.size() - 2);
        std::error_code ec;
        return path.find('"') == std::string::npos
            && fs::equivalent(fs::path(wxString::FromUTF8(path).ToStdWstring()), expected, ec);
    }
};

} // namespace

TEST_CASE_FIXTURE(Layout, "finds the sidecar in the packaged folder")
{
    addExecutable(packaged);
    const std::string command = locate();
    CAPTURE(command);
    CHECK(runs(command, packaged));
}

TEST_CASE_FIXTURE(Layout, "still finds a sidecar file next to the app")
{
    addExecutable(beside);
    const std::string command = locate();
    CAPTURE(command);
    CHECK(runs(command, beside));
}

#ifndef __APPLE__
TEST_CASE_FIXTURE(Layout, "a sidecar file next to the app wins over the packaged folder")
{
    if (beside == packaged.parent_path())
        return; // no .exe suffix: they cannot both exist
    addExecutable(packaged);
    addExecutable(beside);
    const std::string command = locate();
    CAPTURE(command);
    CHECK(runs(command, beside));
}
#endif

TEST_CASE_FIXTURE(Layout, "READER_SIDECAR_CMD wins over the packaged folder")
{
    addExecutable(packaged);
    wxSetEnv("READER_SIDECAR_CMD", "python3 -m reader_sidecar");
    CHECK(locate() == "python3 -m reader_sidecar");
}

TEST_CASE_FIXTURE(Layout, "a folder is never the command")
{
    fs::create_directories(packaged); // a folder named like the executable
    CHECK(locate() == "");
}

TEST_CASE_FIXTURE(Layout, "no sidecar gives an empty command")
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
