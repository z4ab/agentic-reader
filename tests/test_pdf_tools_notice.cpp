// M13.1: the text of the notice that Claude cannot read PDF pages. No window
// is created. tests/acceptance/m13.1.sh checks when and where it shows.
//
// Interface choice where the spec is silent: a public static member of
// ChatPanel (app/src/chat/ChatPanel.h),
//
//   // The notice shown while `pdftoppm` is missing: for this platform, or for
//   // a packaged app when `bundled` is set.
//   static wxString pdfToolsNotice(bool bundled);
//
// so the text can be checked on each platform without a window. Each platform's
// build checks its own text.
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>

#include "chat/ChatPanel.h"

#include <wx/string.h>

#include <string>

TEST_CASE("the notice names the fix for this platform")
{
#if defined(_WIN32)
    const std::string expected =
        "Claude cannot read PDF pages because pdftoppm was not found. Install Poppler, add its "
        "bin folder to PATH, then restart the app.";
#elif defined(__APPLE__)
    const std::string expected =
        "Claude cannot read PDF pages because pdftoppm is not installed. Install it with \"brew "
        "install poppler\", then send your message again.";
#else
    const std::string expected =
        "Claude cannot read PDF pages because pdftoppm is not installed. Install poppler-utils "
        "(Debian, Ubuntu: sudo apt install poppler-utils), then send your message again.";
#endif
    CHECK(ChatPanel::pdfToolsNotice(false).utf8_string() == expected);
}

TEST_CASE("a packaged app asks for a reinstall on every platform")
{
    CHECK(ChatPanel::pdfToolsNotice(true).utf8_string()
          == "Claude cannot read PDF pages because part of the app is missing. Reinstall the app.");
}
