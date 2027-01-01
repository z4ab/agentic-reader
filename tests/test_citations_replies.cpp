// M14.2: what the links of a rendered reply hand to the click handler, and the panel's
// interface for it. The clicks themselves need a window: tests/acceptance/m14.2.sh.
//
// Interface, app/src/chat/ChatPanel.h (from the spec):
//
//   void setCitationHandler(std::function<void(const citations::Target&)> handler);
//
// The first test case checks it with a requires-expression, so that the other test programs
// still build while it is missing.
//
// The other cases go through markdown::toHtml and citations::linkify, as ChatPanel does,
// and pass today: they pin what the click handler can rely on (spec items 2 and 6).
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>

#include "chat/ChatPanel.h"
#include "chat/Citations.h"
#include "chat/Markdown.h"

#include <cstddef>
#include <functional>
#include <string>
#include <vector>

namespace
{

template <typename Panel>
constexpr bool kHasCitationHandler =
    requires(Panel& panel, std::function<void(const citations::Target&)> handler) {
        panel.setCitationHandler(handler);
    };

// The target of every link in the reply, in order.
std::vector<std::string> hrefs(const std::string& reply)
{
    const std::string html = citations::linkify(markdown::toHtml(reply));
    const std::string open = "<a href=\"";
    std::vector<std::string> found;
    for (std::size_t at = 0; (at = html.find(open, at)) != std::string::npos;) {
        at += open.size();
        found.push_back(html.substr(at, html.find('"', at) - at));
    }
    return found;
}

// The page of the reply's only link. 0 when the click handler must do nothing.
int page(const std::string& reply)
{
    const std::vector<std::string> links = hrefs(reply);
    REQUIRE_MESSAGE(links.size() == 1, reply);
    const auto target = citations::parseHref(links[0]);
    return target ? target->page : 0;
}

} // namespace

TEST_CASE("ChatPanel takes a citation handler")
{
    CHECK(kHasCitationHandler<ChatPanel>);
}

TEST_CASE("a page link written by the model behaves like a citation")
{
    CHECK(page("See p. 9.") == 9);
    CHECK(page("See [the method](page:9).") == 9);
    CHECK(page("See [the method](<page:9>).") == 9);
    CHECK(page("See [the method](page:9 \"title\").") == 9);
    CHECK(page("See [the method][m].\n\n[m]: page:9") == 9);
    CHECK(page("See <page:9>.") == 9);
    // Its own target counts, not its text.
    CHECK(page("See [p. 4](page:9).") == 9);
}

TEST_CASE("a link with a bad page is refused")
{
    for (const char* target :
         {"page:", "page:0", "page:-1", "page:+3", "page:03", "page:3x", "page:abc", "page:%33",
          "page:3%20", "page://3", "page:3#5", "page:3?x", "page:3.5", "page:0x3", "PAGE:3",
          "page:2147483651", "page:4294967299", "page:99999999999999999999999", "page:\xd9\xa3"}) {
        CAPTURE(target);
        CHECK(page("[t](" + std::string(target) + ")") == 0);
    }
}

TEST_CASE("a link with another scheme is no citation")
{
    for (const char* target :
         {"https://e.org/p.3", "http://page:3", "mailto:page:3@e.org", "file:///tmp/a.pdf",
          "ftp://e.org/3", "javascript:page:3", "data:text/html,3", "#3", "#page:3", "/page:3",
          "paper.pdf"}) {
        CAPTURE(target);
        CHECK(page("[t](" + std::string(target) + ")") == 0);
        // Nor does its text make it one.
        CHECK(page("[p. 3](" + std::string(target) + ")") == 0);
    }
}

TEST_CASE("the largest page a link can name is far below the limits of int")
{
    CHECK(page("[t](page:999999)") == 999999);
    CHECK(page("[t](page:1000000)") == 0);
}
