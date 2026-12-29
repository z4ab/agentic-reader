// M13.3 (implementer): a `result` after Stop whose reply has no text yet. The
// session id is kept so the chat can resume, and no message is added.
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>

#include "chat/ChatList.h"
#include "project/Project.h"

#include <atomic>
#include <chrono>
#include <filesystem>
#include <optional>
#include <string>
#include <variant>

namespace fs = std::filesystem;

namespace {

class TempDir
{
public:
    TempDir()
    {
        static std::atomic<int> counter{0};
        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        m_path = fs::temp_directory_path()
            / ("agentic-reader-test-chat-list-stopped-" + std::to_string(stamp) + "-"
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

protocol::Result resultFor(const std::string& chatId, const std::string& sessionId)
{
    protocol::Result result;
    result.chatId = chatId;
    result.sessionId = sessionId;
    result.costUsd = 0.002;
    return result;
}

} // namespace

TEST_CASE("chat_list_stopped: a stopped reply with blank text keeps the session id only")
{
    for (const std::string text : {"", " \r\n\t\n"}) {
        CAPTURE(text);
        TempDir tmp;
        std::string error;
        const auto project = Project::open(tmp.path(), error);
        REQUIRE(project);
        std::string now = "2026-10-12T10:00:00Z";
        ChatList list(project.get(), [&now] { return now; });
        const std::string id = list.create(error);
        REQUIRE(list.addUserMessage(id, "Stop at once", error));
        now = "2026-10-12T10:00:05Z";
        REQUIRE(list.addResult(id, text, resultFor(id, "sess-1"), error, true));
        CHECK(error.empty());

        // Read back from disk, as after a restart.
        const auto reopened = Project::open(tmp.path(), error);
        REQUIRE(reopened);
        const ChatList again(reopened.get());
        REQUIRE(again.find(id) != nullptr);
        CHECK(again.find(id)->sessionId == std::optional<std::string>("sess-1"));
        CHECK(again.find(id)->updated == now);
        REQUIRE(again.transcript(id).size() == 1);
        CHECK(again.transcript(id)[0].role == "user");
        CHECK(std::holds_alternative<protocol::ResumeChat>(
            chatlist::openMessage(*again.find(id))));
    }
}

TEST_CASE("chat_list_stopped: a finished reply with blank text is still added")
{
    ChatList list(nullptr);
    std::string error;
    const std::string id = list.create(error);
    REQUIRE(list.addResult(id, "", resultFor(id, "sess-1"), error));
    REQUIRE(list.transcript(id).size() == 1);
    CHECK_FALSE(list.transcript(id)[0].incomplete);
}

TEST_CASE("chat_list_stopped: isBlank")
{
    CHECK(chatlist::isBlank(""));
    CHECK(chatlist::isBlank(" \t\r\n\f\v"));
    CHECK_FALSE(chatlist::isBlank(" \n."));
    CHECK_FALSE(chatlist::isBlank("\xc3\xa9"));
}
