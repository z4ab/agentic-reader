// M13.6: what the sidecar writes to stderr before it exits is in the log when
// SidecarClient::shutdown() returns, and waiting for it never hangs the app.
//
// Choices where the spec is silent:
// - No new interface. The tests use only the public SidecarClient calls and
//   the log file, because the spec names no other signature.
// - The late line comes 50 ms after stdout closes, so a shutdown that does not
//   wait for stderr fails every time instead of now and then.
// - "Every line" includes a burst and a last line with no newline, because a
//   crash report often ends that way.
// - The 1 s limit is on the whole shutdown() call. The fake exits at once on
//   stdin EOF, so the call is all delay.
// - "At once" is under 300 ms, which is less than the 500 ms stderr wait, so a
//   background shutdown that waits for stderr fails.
// - "Nothing is written after the client is destroyed" covers both kinds of
//   shutdown, and "[app]" lines as well as sidecar lines, because the spec
//   makes no exception.
// - POSIX only: the fakes are shell scripts, as in test_sidecar_client.cpp.
//
// Every process a fake leaves behind records its PID in `pids`. The fixture
// kills those, and each one also ends by itself.
#define DOCTEST_CONFIG_IMPLEMENT
#include <doctest/doctest.h>

#include "agent/SidecarClient.h"

#include <wx/app.h>
#include <wx/evtloop.h>
#include <wx/init.h>
#include <wx/utils.h>

#include <chrono>
#include <csignal>
#include <filesystem>
#include <fstream>
#include <functional>
#include <sstream>
#include <string>

#include <sys/types.h>

namespace fs = std::filesystem;
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;

namespace
{

// Closes stdout on stdin EOF, then writes one stderr line and exits.
const char* const kLateLine = R"sh(#!/bin/sh
echo '{"type":"ready","version":"fake-log"}'
while IFS= read -r line; do :; done
exec >&-
sleep 0.05
echo "late stderr line" >&2
)sh";

// As kLateLine, with 500 lines and an unterminated last one.
const char* const kLateBurst = R"sh(#!/bin/sh
echo '{"type":"ready","version":"fake-log"}'
while IFS= read -r line; do :; done
exec >&-
sleep 0.05
i=1
while [ $i -le 500 ]; do echo "burst line $i." >&2; i=$((i + 1)); done
printf 'last words' >&2
)sh";

// Exits on stdin EOF and leaves a child that holds only stderr open.
const char* const kStderrHolder = R"sh(#!/bin/sh
dir="$(dirname "$0")"
sleep 20 </dev/null >/dev/null &
echo $! >> "$dir/pids"
echo '{"type":"ready","version":"fake-log"}'
while IFS= read -r line; do :; done
echo "last line of the sidecar" >&2
)sh";

// As kStderrHolder, but the child writes to stderr once the file `go` exists,
// then creates `wrote`. It gives up after about 20 s.
const char* const kLateChild = R"sh(#!/bin/sh
dir="$(dirname "$0")"
(
  trap '' PIPE
  i=0
  while [ ! -e "$dir/go" ] && [ $i -lt 400 ]; do
    sleep 0.05 2>/dev/null
    i=$((i + 1))
  done
  echo "written after destruction" >&2
  : > "$dir/wrote"
) </dev/null >/dev/null &
echo $! >> "$dir/pids"
echo '{"type":"ready","version":"fake-log"}'
while IFS= read -r line; do :; done
)sh";

// Ignores stdin EOF and SIGTERM, and reports SIGTERM on stderr. Only SIGKILL
// stops it early. It gives up after about 20 s.
const char* const kStubborn = R"sh(#!/bin/sh
dir="$(dirname "$0")"
trap '' PIPE
trap 'echo "got SIGTERM" >&2' TERM
echo $$ >> "$dir/pids"
echo '{"type":"ready","version":"fake-log"}'
while IFS= read -r line; do :; done
i=0
while [ $i -lt 400 ]; do
  sleep 0.05 >/dev/null 2>&1
  i=$((i + 1))
done
)sh";

std::string readFile(const fs::path& path)
{
    std::ifstream in(path, std::ios::binary);
    std::stringstream text;
    text << in.rdbuf();
    return text.str();
}

std::string readLog(const wxString& name = "sidecar.log")
{
    return readFile(SidecarClient::logPath(name).utf8_string());
}

bool contains(const std::string& text, const std::string& part)
{
    return text.find(part) != std::string::npos;
}

struct Sink : wxEvtHandler
{
    int ready = 0;
    int down = 0;

    Sink()
    {
        Bind(EVT_SIDECAR_READY, [this](wxThreadEvent&) { ++ready; });
        Bind(EVT_SIDECAR_DOWN, [this](wxThreadEvent&) { ++down; });
        Bind(EVT_SIDECAR_MESSAGE, [](wxThreadEvent&) {});
    }
};

// One loop for the whole program, owned by main(). A reader thread that posts
// an event wakes the active loop, so a loop per runUntil() call could be
// destroyed under it.
wxConsoleEventLoop* g_loop = nullptr;

// Runs the event loop until `done` returns true or `timeout` passes.
bool runUntil(const std::function<bool()>& done, std::chrono::milliseconds timeout)
{
    const auto end = Clock::now() + timeout;
    while (!done()) {
        if (Clock::now() > end)
            return false;
        g_loop->DispatchTimeout(20);
        wxTheApp->ProcessPendingEvents();
    }
    return true;
}

void runFor(std::chrono::milliseconds time)
{
    runUntil([] { return false; }, time);
}

long long msSince(Clock::time_point start)
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start).count();
}

struct Fixture
{
    fs::path dir;

    Fixture()
    {
        dir = fs::temp_directory_path()
            / ("reader-sidecar-log-test-" + std::to_string(wxGetProcessId()));
        fs::remove_all(dir);
        fs::create_directories(dir / "home");
        wxSetEnv("HOME", (dir / "home").string());
        wxSetEnv("XDG_DATA_HOME", (dir / "home" / ".local" / "share").string());
        wxSetEnv("READER_SIDECAR_CMD", "sh \"" + (dir / "fake.sh").string() + "\"");
    }

    ~Fixture()
    {
        std::ifstream pids(dir / "pids");
        for (long pid = 0; pids >> pid;) {
            if (pid > 1)
                ::kill(static_cast<pid_t>(pid), SIGKILL);
        }
        // Lets wx collect the exit status of the fakes.
        runFor(50ms);
        wxUnsetEnv("READER_SIDECAR_CMD");
        std::error_code ignored;
        fs::remove_all(dir, ignored);
    }

    void useFake(const char* script) const { std::ofstream(dir / "fake.sh") << script; }

    // The PID the fake recorded, or 0.
    pid_t recordedPid() const
    {
        long pid = 0;
        std::ifstream(dir / "pids") >> pid;
        return static_cast<pid_t>(pid);
    }
};

} // namespace

TEST_CASE_FIXTURE(Fixture, "a stderr line written after stdout closed is logged, 50 times in a row")
{
    useFake(kLateLine);
    int logged = 0;
    for (int i = 0; i < 50; ++i) {
        CAPTURE(i);
        // One log per run, or a late line of the run before could count here.
        const wxString logName = wxString::Format("sidecar-%d.log", i);
        Sink sink;
        SidecarClient client(&sink);
        client.setLogName(logName);
        REQUIRE(client.start());
        REQUIRE(runUntil([&] { return sink.ready == 1; }, 10s));
        client.shutdown();
        // Read before the client is destroyed: shutdown() alone must do it.
        if (contains(readLog(logName), "late stderr line\n"))
            ++logged;
        CHECK(sink.down == 0);
    }
    CHECK(logged == 50);
}

TEST_CASE_FIXTURE(Fixture, "a burst and an unterminated last line are complete in the log")
{
    useFake(kLateBurst);
    Sink sink;
    SidecarClient client(&sink);
    REQUIRE(client.start());
    REQUIRE(runUntil([&] { return sink.ready == 1; }, 10s));
    client.shutdown();

    const std::string log = readLog();
    int found = 0;
    for (int i = 1; i <= 500; ++i) {
        if (contains(log, "burst line " + std::to_string(i) + ".\n"))
            ++found;
    }
    CHECK(found == 500);
    CHECK(contains(log, "last words"));
}

TEST_CASE_FIXTURE(Fixture, "a child that holds stderr open delays shutdown by 1 s at most")
{
    useFake(kStderrHolder);
    Sink sink;
    SidecarClient client(&sink);
    REQUIRE(client.start());
    REQUIRE(runUntil([&] { return sink.ready == 1; }, 10s));

    const auto start = Clock::now();
    client.shutdown();
    CHECK(msSince(start) < 1000);

    // The child must still be there, or this test proves nothing.
    REQUIRE(recordedPid() > 1);
    CHECK(::kill(recordedPid(), 0) == 0);

    const std::string log = readLog();
    CHECK(contains(log, "last line of the sidecar\n"));
    // Shutdown goes on as before: the sidecar has exited, so no signals.
    CHECK(contains(log, "[app] sidecar stopped"));
    CHECK_FALSE(contains(log, "SIGTERM"));
    CHECK_FALSE(contains(log, "SIGKILL"));
}

TEST_CASE_FIXTURE(Fixture, "nothing is logged after the client is destroyed")
{
    useFake(kLateChild);
    Sink sink;
    {
        SidecarClient client(&sink);
        REQUIRE(client.start());
        REQUIRE(runUntil([&] { return sink.ready == 1; }, 10s));
        client.shutdown();
    }
    const std::string before = readLog();
    REQUIRE(contains(before, "[app] sidecar stopped"));

    std::ofstream(dir / "go").close();
    REQUIRE(runUntil([&] { return fs::exists(dir / "wrote"); }, 10s));
    // Time for a reader thread to pick the line up.
    runFor(300ms);
    CHECK(readLog() == before);
}

TEST_CASE_FIXTURE(Fixture, "nothing is logged after destruction when the shutdown is in the background")
{
    useFake(kStubborn);
    Sink sink;
    {
        SidecarClient client(&sink);
        REQUIRE(client.start());
        REQUIRE(runUntil([&] { return sink.ready == 1; }, 10s));
        client.shutdownInBackground();
    }
    const std::string before = readLog();
    const pid_t pid = recordedPid();
    REQUIRE(pid > 1);

    // SIGTERM after 3 s, SIGKILL after 1 s more. The fake answers SIGTERM on
    // stderr. The event loop collects the exit, so kill() then fails.
    CHECK(runUntil([&] { return ::kill(pid, 0) != 0; }, 10s));
    runFor(300ms);
    CHECK(readLog() == before);
    CHECK(sink.down == 0);
}

TEST_CASE_FIXTURE(Fixture, "shutdownInBackground returns at once while stderr is held open")
{
    useFake(kStderrHolder);
    Sink sink;
    auto start = Clock::now();
    {
        SidecarClient client(&sink);
        REQUIRE(client.start());
        REQUIRE(runUntil([&] { return sink.ready == 1; }, 10s));

        start = Clock::now();
        client.shutdownInBackground();
        CHECK(msSince(start) < 300);
        start = Clock::now();
    }
    // Destroying the client does not wait either.
    CHECK(msSince(start) < 300);
}

TEST_CASE_FIXTURE(Fixture, "SIGTERM still comes after 3 s and SIGKILL 1 s later")
{
    useFake(kStubborn);
    Sink sink;
    SidecarClient client(&sink);
    REQUIRE(client.start());
    REQUIRE(runUntil([&] { return sink.ready == 1; }, 10s));

    const auto start = Clock::now();
    client.shutdown();
    const long long ms = msSince(start);
    CHECK(ms >= 3950);
    CHECK(ms < 5500);

    const std::string log = readLog();
    const auto term = log.find("[app] sidecar still running after 3 s, sending SIGTERM");
    const auto answer = log.find("got SIGTERM\n");
    const auto kill = log.find("[app] sidecar still running, sending SIGKILL");
    REQUIRE(term != std::string::npos);
    REQUIRE(answer != std::string::npos);
    REQUIRE(kill != std::string::npos);
    CHECK(term < answer);
    CHECK(answer < kill);
}

int main(int argc, char** argv)
{
    wxInitializer init;
    if (!init.IsOk())
        return 1;
    wxConsoleEventLoop loop;
    wxEventLoopActivator activate(&loop);
    g_loop = &loop;
    doctest::Context context(argc, argv);
    return context.run();
}
