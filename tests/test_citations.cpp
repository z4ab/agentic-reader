// M14.1: page citations in a rendered reply become internal links.
//
// Interface, app/src/chat/Citations.h (from the spec: no wx types, UTF-8,
// never throws):
//
//   namespace citations
//   {
//   struct Target { int page; };   // 1-based
//   std::string linkify(std::string_view html);   // HTML from markdown::toHtml
//   std::string href(const Target& target);       // "page:N"
//   std::optional<Target> parseHref(std::string_view href);
//   }
//
// Choices where the spec is silent, each with its reason:
//   - The anchor is exactly <a href="page:N">, with no other attribute, because
//     item 1 gives that form and the unchanged-bytes check needs to undo it.
//   - The link covers the citation from "p" to its last digit, without spaces
//     or a dash after it, because item 1 wraps only the citation.
//   - Lists of allowed characters are closed: a tab, a thin space or two line
//     breaks after "p." give no link, because item 2 names every allowed form.
//   - A second number that breaks item 3 (0, leading 0, 7 digits) also falls
//     back to the first number, because it is then no range at all (item 4).
//   - "Letter" after the last digit includes non-ASCII letters, because item 5
//     says so for the character before "p" and a word is a word on both sides.
//   - Non-ASCII punctuation and spaces are not letters, so a citation next to a
//     curly quote or a long dash is linked: replies often contain them.
//   - An entity next to a citation (&quot;, &amp;) is not a letter, because md4c
//     writes punctuation that way.
//   - Only whole tag names count, so <abbr> is not <a>: item 6 names elements.
//   - An unclosed <code>, <pre>, <a> or tag protects the rest of the input,
//     because a missing link does less harm than broken markup.
//   - A closing tag with no opening tag protects nothing, because no element is
//     open there.
//   - parseHref is exact: lower case, no spaces around it, because only href()
//     writes these.
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>

#include "chat/Citations.h"
#include "chat/Markdown.h"

#include <optional>
#include <string>
#include <string_view>

namespace
{

#define NBSP "\xc2\xa0"
#define NNBSP "\xe2\x80\xaf"
#define EN_DASH "\xe2\x80\x93"
#define EM_DASH "\xe2\x80\x94"

const std::string kOpen = "<a href=\"page:";

bool contains(const std::string& haystack, const std::string& needle)
{
    return haystack.find(needle) != std::string::npos;
}

std::string link(int page, const std::string& text)
{
    return kOpen + std::to_string(page) + "\">" + text + "</a>";
}

std::string render(std::string_view markdown)
{
    return citations::linkify(markdown::toHtml(markdown));
}

// Removes the anchors linkify adds, so the rest can be compared byte for byte.
std::string withoutCitationLinks(std::string html)
{
    const std::string close = "</a>";
    std::size_t at = 0;
    while ((at = html.find(kOpen, at)) != std::string::npos) {
        const auto tagEnd = html.find("\">", at);
        if (tagEnd == std::string::npos)
            return "unterminated citation tag: " + html;
        html.erase(at, tagEnd + 2 - at);
        const auto end = html.find(close, at);
        if (end == std::string::npos)
            return "unclosed citation link: " + html;
        html.erase(end, close.size());
        at = end;
    }
    return html;
}

void checkUnchanged(const std::string& html)
{
    CAPTURE(html);
    CHECK(citations::linkify(html) == html);
}

// Plain text is valid input: a fragment with no tags.
void checkLinked(const std::string& before, int page, const std::string& citation,
                 const std::string& after)
{
    const std::string html = before + citation + after;
    CAPTURE(html);
    CHECK(citations::linkify(html) == before + link(page, citation) + after);
}

const char* const kReply =
    "# Summary (p. 1)\n\n"
    "The model\xe2\x80\x99s \"core\" is on **p. 4**, see pp. 12" EN_DASH "14 and p." NBSP "7.\n"
    "Also p.\n9, `p. 3` and [p. 5](https://example.org/p.12 \"p. 6\").\n\n"
    "- caf\xc3\xa9 (P. 21)\n- AT&T, pp. 3, 7\n\n"
    "| Part | Where |\n|---|---|\n| One | p. 8 |\n\n"
    "https://example.org/p.12\n\n"
    "```cpp\nint x = a < b; // p. 10\n```\n\n"
    "End, p. 123456.\n\n```\nnot closed p. 11";

} // namespace

// ---- Items 1 and 2: the basic forms ----

TEST_CASE("a citation in rendered Markdown is linked")
{
    CHECK(contains(render("Shown there (p. 12)."), "(" + link(12, "p. 12") + ")."));
    CHECK(contains(render("P. 3 shows it"), link(3, "P. 3") + " shows it"));
    CHECK(contains(render("see p.12 now"), "see " + link(12, "p.12") + " now"));
    CHECK(contains(render("see pp. 12-14 now"), "see " + link(12, "pp. 12-14") + " now"));
    CHECK(contains(render("see pp. 12" EN_DASH "14 now"),
                   "see " + link(12, "pp. 12" EN_DASH "14") + " now"));
    CHECK(contains(render("It is on p. 7."), "on " + link(7, "p. 7") + "."));
}

TEST_CASE("a citation inside bold, italics, a heading, a list and a table is linked")
{
    CHECK(contains(render("See **p. 4** there"), "<strong>" + link(4, "p. 4") + "</strong>"));
    CHECK(contains(render("See _p. 4_ there"), "<em>" + link(4, "p. 4") + "</em>"));
    CHECK(contains(render("# Intro p. 2\n"), "Intro " + link(2, "p. 2") + "</h1>"));
    CHECK(contains(render("- one\n- two p. 5\n"), "<li>two " + link(5, "p. 5") + "</li>"));

    const std::string table = render("| Part | p. 2 |\n|---|---|\n| One | p. 8 |\n");
    REQUIRE(contains(table, "<td"));
    CHECK(contains(table, link(2, "p. 2") + "</th>"));
    CHECK(contains(table, link(8, "p. 8") + "</td>"));
}

TEST_CASE("two citations in one line are both linked")
{
    CHECK(citations::linkify("<p>See p. 3 and pp. 10-12.</p>\n") ==
          "<p>See " + link(3, "p. 3") + " and " + link(10, "pp. 10-12") + ".</p>\n");
    CHECK(citations::linkify("p. 1;p. 2") == link(1, "p. 1") + ";" + link(2, "p. 2"));
}

TEST_CASE("p and pp are matched in either case")
{
    checkLinked("", 3, "p. 3", "");
    checkLinked("", 3, "P. 3", "");
    checkLinked("", 3, "pp. 3", "");
    checkLinked("", 3, "PP. 3", "");
    checkLinked("", 3, "Pp. 3", "");
    checkLinked("", 3, "pP. 3", "");
}

TEST_CASE("each allowed space after the dot is matched and kept")
{
    checkLinked("see ", 12, "p.12", " now");
    checkLinked("see ", 12, "p. 12", " now");
    checkLinked("see ", 12, "p.   12", " now");
    checkLinked("see ", 12, "p.\n12", " now");
    checkLinked("see ", 12, "p." NBSP "12", " now");
    checkLinked("see ", 12, "p.&nbsp;12", " now");
    checkLinked("see ", 12, "p." NNBSP "12", " now");

    // As md4c writes them: a soft break, and an entity it may decode.
    CHECK(contains(render("see p.\n12 now"), link(12, "p.\n12")));
    const std::string entity = render("see p.&nbsp;12 now");
    CHECK((contains(entity, link(12, "p." NBSP "12")) ||
           contains(entity, link(12, "p.&nbsp;12"))));
}

TEST_CASE("other text between p and the number is not a citation")
{
    checkUnchanged("p 12");
    checkUnchanged("p12");
    checkUnchanged("p .12");
    checkUnchanged("p.. 12");
    checkUnchanged("p.\t12");
    checkUnchanged("p.\n\n12");
    checkUnchanged("p.\xe2\x80\x89" "12"); // thin space
    checkUnchanged("p.&amp;12");
    checkUnchanged("p. x12");
    checkUnchanged("p. -12");
    checkUnchanged("page 12");
    checkUnchanged("p = 0.05");
    checkUnchanged("p.");
    checkUnchanged("p. ");
}

// ---- Item 3: page numbers ----

TEST_CASE("a page number has 1 to 6 digits and no leading zero")
{
    checkLinked("", 1, "p. 1", "");
    checkLinked("", 100, "p. 100", "");
    checkLinked("", 999999, "p. 999999", "");
    checkUnchanged("p. 0");
    checkUnchanged("p. 012");
    checkUnchanged("p. 1234567");
    checkUnchanged("p. 99999999999999999999999");
}

// ---- Item 4: ranges ----

TEST_CASE("a range is one link to its first page")
{
    for (const char* dash : {"-", EN_DASH, EM_DASH}) {
        const std::string d = dash;
        checkLinked("see ", 12, "pp. 12" + d + "14", ".");
        checkLinked("see ", 12, "p. 12" + d + "14", ".");
        checkLinked("see ", 12, "pp. 12 " + d + " 14", ".");
        checkLinked("see ", 12, "pp. 12 " + d + "14", ".");
        checkLinked("see ", 12, "pp. 12" + d + "  14", ".");
        checkLinked("see ", 12, "pp.12" + d + "14", ".");
    }
}

TEST_CASE("the second number of a range does not change the target")
{
    checkLinked("", 14, "pp. 14-12", "");
    checkLinked("", 14, "pp. 14-14", "");
    checkLinked("", 1, "pp. 1-999999", "");
}

TEST_CASE("a range that fails falls back to its first number")
{
    // Item 5 fails after the second number.
    checkLinked("", 12, "pp. 12", "-14b");
    checkLinked("", 12, "pp. 12", "-14_");
    checkLinked("", 12, "pp. 12", "-14.5");
    checkLinked("", 12, "pp. 12", "-14,5");
    checkLinked("", 12, "pp. 12", " " EN_DASH " 14b");
    checkLinked("", 12, "pp. 12", EM_DASH "14\xc3\xa9");
    // The second part is not a page number.
    checkLinked("", 12, "pp. 12", "-0");
    checkLinked("", 12, "pp. 12", "-014");
    checkLinked("", 12, "pp. 12", "-1234567");
    checkLinked("", 12, "pp. 12", "-");
    checkLinked("", 12, "pp. 12", " - ");
    checkLinked("", 12, "pp. 12", "--14");
    checkLinked("", 12, "p. 12", " " EM_DASH " see there");
    checkLinked("", 12, "p. 12", EN_DASH "<em>14</em>");
}

TEST_CASE("no fallback when the first number fails too")
{
    checkUnchanged("pp. 0-14");
    checkUnchanged("pp. 012-14");
    checkUnchanged("pp. 1234567-14");
    checkUnchanged("pp. 3b-14");
    checkUnchanged("pp. 1.5-14");
}

TEST_CASE("text after a range or in a list of pages stays plain")
{
    checkLinked("", 12, "pp. 12-14", "-16");
    checkLinked("", 3, "pp. 3", ", 7");
    checkLinked("", 3, "pp. 3-5", ", 7-9");
}

// ---- Item 5: boundaries ----

TEST_CASE("a citation does not start inside a word, a path or a number")
{
    for (const char* before : {"a", "Z", "7", "_", "/", "\\", ".", "-"})
        checkUnchanged(std::string(before) + "p. 5");
    checkUnchanged("app. 5");
    checkUnchanged("stop. 5");
    checkUnchanged("ppp. 5");
    checkUnchanged("docs/p.12");
    checkUnchanged("docs\\p.12");
}

TEST_CASE("a citation may follow other ASCII characters and markup")
{
    for (const char* before : {"(", "[", ":", ";", ",", "\"", "'", "=", "\n", " ", "<p>", "&quot;",
                               "&amp;", "&lt;"})
        checkLinked(before, 5, "p. 5", "");
}

TEST_CASE("a citation does not touch a non-ASCII letter")
{
    // e acute, a grave (its last byte equals the last byte of U+00A0), sharp s,
    // Greek alpha, Cyrillic pe, a CJK ideograph.
    for (const char* letter : {"\xc3\xa9", "\xc3\xa0", "\xc3\x9f", "\xce\xb1", "\xd0\xbf",
                               "\xe4\xb8\xad"}) {
        checkUnchanged(std::string(letter) + "p. 5");
        checkUnchanged("p. 5" + std::string(letter));
    }
}

TEST_CASE("a citation may touch non-ASCII punctuation and spaces")
{
    // No-break spaces, long dashes, curly quotes, guillemets, a bullet.
    for (const char* mark : {NBSP, NNBSP, EN_DASH, EM_DASH, "\xe2\x80\x98", "\xe2\x80\x9c",
                             "\xc2\xab", "\xe2\x80\xa2"})
        checkLinked(mark, 5, "p. 5", "");
    // Also an ellipsis.
    for (const char* mark : {NBSP, NNBSP, EN_DASH, EM_DASH, "\xe2\x80\x99", "\xe2\x80\x9d",
                             "\xc2\xbb", "\xe2\x80\xa6"})
        checkLinked("", 5, "p. 5", mark);
    checkLinked("caf\xc3\xa9 ", 5, "p. 5", " \xc3\xa9t\xc3\xa9");
}

TEST_CASE("a citation does not end inside a word or a number")
{
    checkUnchanged("p. 3b");
    checkUnchanged("p. 3B");
    checkUnchanged("p. 3_");
    checkUnchanged("p. 1.5");
    checkUnchanged("p. 1,5");
    checkUnchanged("p. 12.0");
}

TEST_CASE("a citation may end before punctuation, markup or the end")
{
    for (const char* after : {".", ",", ". Next", ", 7", ".)", ".x", ")", ";", ":", "?", "/", "-",
                              "\n", " ", "</p>", "&quot;", "&amp;4"})
        checkLinked("", 3, "p. 3", after);
}

// ---- Items 6 and 7: elements, tags and text runs ----

TEST_CASE("the unlinked examples also stay plain through Markdown")
{
    for (const char* text : {"p. 0", "p. 012", "p. 1234567", "p. 1.5", "p. 3b", "app. 5",
                             "stop. 5", "p 12", "page 12", "p = 0.05", "docs/p.12"})
        checkUnchanged(markdown::toHtml(std::string("Text ") + text + " end"));
}

TEST_CASE("code is never linked")
{
    const std::string span = markdown::toHtml("Use `p. 3` here");
    REQUIRE(contains(span, "<code>p. 3</code>"));
    checkUnchanged(span);

    const std::string fence = markdown::toHtml("```text\nsee p. 3\nand pp. 4-5\n```\n");
    REQUIRE(contains(fence, "<pre"));
    checkUnchanged(fence);

    const std::string unclosed = markdown::toHtml("Intro\n\n```\nsee p. 3");
    REQUIRE(contains(unclosed, "<pre"));
    checkUnchanged(unclosed);

    checkUnchanged("<pre>p. 3</pre>");
    checkUnchanged("<pre><code class=\"language-cpp\">p. 3 &lt; p. 4</code> p. 5</pre>");
    checkUnchanged("<code><em>p. 3</em> p. 4</code>");
}

TEST_CASE("existing links are never linked again")
{
    const std::string text = markdown::toHtml("See [p. 12](https://example.org/a) now");
    REQUIRE(contains(text, ">p. 12</a>"));
    checkUnchanged(text);

    const std::string bold = markdown::toHtml("See [**p. 12** and p. 13](https://example.org/a)");
    REQUIRE(contains(bold, "<strong>p. 12</strong>"));
    checkUnchanged(bold);

    const std::string bare = markdown::toHtml("See https://example.org/p.12 now");
    REQUIRE(contains(bare, ">https://example.org/p.12</a>"));
    checkUnchanged(bare);

    // So a second pass changes nothing.
    const std::string once = render(kReply);
    CHECK(citations::linkify(once) == once);
}

TEST_CASE("text inside a tag is never linked")
{
    const std::string image = markdown::toHtml("![see p. 4](x.png \"on p. 5\")");
    REQUIRE(contains(image, "<img"));
    REQUIRE(contains(image, "p. 4"));
    checkUnchanged(image);
    checkUnchanged("<td title=\"(p. 4)\">x</td>");
}

TEST_CASE("linking resumes after code, a code block and a link")
{
    CHECK(citations::linkify("<code>p. 1</code> p. 2") == "<code>p. 1</code> " + link(2, "p. 2"));
    CHECK(citations::linkify("<pre><code>p. 1\n</code></pre>\n<p>p. 2</p>") ==
          "<pre><code>p. 1\n</code></pre>\n<p>" + link(2, "p. 2") + "</p>");
    CHECK(citations::linkify("<a href=\"https://a\">p. 1</a> p. 2") ==
          "<a href=\"https://a\">p. 1</a> " + link(2, "p. 2"));
}

TEST_CASE("elements whose names only start like a or pre are linked")
{
    checkLinked("<abbr>", 3, "p. 3", "</abbr>");
    checkLinked("<prefix>", 3, "p. 3", "</prefix>");
}

TEST_CASE("raw HTML in a reply is text, so a citation in it is linked")
{
    CHECK(contains(render("x <code>p. 3</code> y"),
                   "&lt;code&gt;" + link(3, "p. 3") + "&lt;/code&gt;"));
}

TEST_CASE("a tag between the parts of a citation means no link")
{
    checkUnchanged("p. <strong>12</strong>");
    checkUnchanged("p.<br>12");
    checkUnchanged("p.<br>\n12");
    checkUnchanged("p<em>.</em> 12");
    checkUnchanged("<em>p.</em> 12");
    checkUnchanged(markdown::toHtml("see p. **12** now"));
    checkUnchanged(markdown::toHtml("see p.  \n12 now")); // hard line break
}

// ---- Unchanged bytes, malformed input and streaming ----

TEST_CASE("text without a citation comes back identical")
{
    // Every sample in test_markdown.cpp.
    for (const char* sample :
         {"# Attention\n\nBody text.\n\n## Details\n",
          "```cpp\nint x = a < b && c;\n**not bold**\n```\n",
          "Intro\n\n```python\ndef f(x):\n    return x",
          "**bold** *it* `code`\n\n- one\n- two\n",
          "Before\n\n<script>alert(1)</script>\n\n"
          "Inline <b>bold?</b> and <img src=x onerror=y> end.\n\n"
          "<div>block html</div>\n",
          "AT&T and 1 < 2",
          "See [the paper](https://arxiv.org/abs/1706.03762) now.",
          "Unicode: \xc3\xa9 \xe2\x88\x9a",
          "",
          "a < b & c > d <b>x</b>",
          "# not a heading\n**not bold** [not](a link) `not code`",
          "line one\nline two"}) {
        checkUnchanged(markdown::toHtml(sample));
        checkUnchanged(markdown::escapeText(sample));
    }
}

TEST_CASE("only links are added to a full reply")
{
    const std::string html = markdown::toHtml(kReply);
    const std::string linked = citations::linkify(html);
    CHECK(withoutCitationLinks(linked) == html);
    for (const std::string& expected :
         {link(1, "p. 1"), link(4, "p. 4"), link(12, "pp. 12" EN_DASH "14"), link(7, "p." NBSP "7"),
          link(9, "p.\n9"), link(21, "P. 21"), link(3, "pp. 3"), link(8, "p. 8"),
          link(123456, "p. 123456")}) {
        CAPTURE(expected);
        CHECK(contains(linked, expected));
    }
    for (int page : {5, 6, 10, 11}) {
        CAPTURE(page);
        CHECK_FALSE(contains(linked, kOpen + std::to_string(page) + "\""));
    }
}

TEST_CASE("the view is not read past its end")
{
    const std::string_view text = "p. 123-45";
    CHECK(citations::linkify(text.substr(0, 4)) == link(1, "p. 1"));
    CHECK(citations::linkify(text.substr(0, 7)) == link(123, "p. 123") + "-");
    CHECK(citations::linkify(text.substr(0, 3)) == "p. ");
    CHECK(citations::linkify(std::string_view()) == "");
}

TEST_CASE("truncated HTML keeps its bytes and gets no link inside a tag")
{
    checkUnchanged("<a href=\"p. 4");
    checkUnchanged("<img alt=\"p. 4");
    checkUnchanged("<");
    checkUnchanged("</");
    checkUnchanged("<p");
    checkUnchanged("<code>p. 3");
    checkUnchanged("<pre>p. 3");
    checkUnchanged("<a href=\"https://a\">p. 3");
    checkUnchanged("<pre><code>p. 3</code");
    checkLinked("<p>", 3, "p. 3", "");
    checkLinked("<p>", 3, "p. 3", "<");
    checkLinked("<p>", 3, "p. 3", "</p");
}

TEST_CASE("malformed HTML keeps its bytes")
{
    checkLinked("</code>", 3, "p. 3", "");
    checkLinked("</pre></a>", 3, "p. 3", "");

    const std::string withNul("x\0 p. 3\0", 8);
    for (const std::string& html :
         {std::string("<<p>>p. 3"), std::string("<>p. 3</>"), std::string("p. 3 < p. 4 > p. 5"),
          std::string("<code>p. 1</pre>p. 2</code>p. 3"), std::string("</a></a><a>p. 1"),
          std::string("&p. 3&nbsp"), std::string("p.&nbsp12"), std::string("p.&nbsp"), withNul}) {
        CAPTURE(html);
        CHECK(withoutCitationLinks(citations::linkify(html)) == html);
    }
}

TEST_CASE("cut or invalid UTF-8 keeps its bytes")
{
    for (const char* html :
         {"p.\xc2", "p.\xe2", "p.\xe2\x80", "p. 12\xe2", "p. 12\xe2\x80", "p. 12\xe2\x80 14",
          "\xa0p. 3", "\xffp. 3\xff", "\xc3p. 3", "\xf0\x9f\x98p. 3", "p. 3\xf0\x9f"}) {
        CAPTURE(std::string(html));
        CHECK(withoutCitationLinks(citations::linkify(html)) == html);
    }
    // The bytes of these spaces are not matched one by one.
    checkUnchanged("p.\xc2" "12");
    checkUnchanged("p.\xe2\x80" "12");
}

TEST_CASE("every prefix of a reply, as when streaming, is handled")
{
    const std::string reply = kReply;
    for (std::size_t n = 0; n <= reply.size(); ++n) {
        CAPTURE(n);
        const std::string html = markdown::toHtml(std::string_view(reply).substr(0, n));
        CHECK(withoutCitationLinks(citations::linkify(html)) == html);
    }
}

TEST_CASE("every prefix and suffix of the HTML is handled")
{
    const std::string html = markdown::toHtml(kReply);
    for (std::size_t n = 0; n <= html.size(); ++n) {
        CAPTURE(n);
        const std::string head = html.substr(0, n);
        const std::string tail = html.substr(n);
        CHECK(withoutCitationLinks(citations::linkify(head)) == head);
        CHECK(withoutCitationLinks(citations::linkify(tail)) == tail);
    }
}

// ---- href and parseHref ----

TEST_CASE("href and parseHref round-trip")
{
    CHECK(citations::href(citations::Target{12}) == "page:12");
    for (int page : {1, 9, 10, 12, 100, 999999}) {
        CAPTURE(page);
        const std::optional<citations::Target> target =
            citations::parseHref(citations::href(citations::Target{page}));
        REQUIRE(target.has_value());
        CHECK(target->page == page);
    }
}

TEST_CASE("parseHref rejects everything else")
{
    for (const char* text :
         {"page:", "page:0", "page:-1", "page:12x", "page:99999999999", "https://a", "", "page",
          "12", "page:012", "page:1234567", "page:+1", "page: 1", "page:1 ", " page:1", "page:1-2",
          "page:1.5", "page:x", "PAGE:1", "xpage:1", "page:page:1", "#page=1"}) {
        CAPTURE(std::string(text));
        CHECK_FALSE(citations::parseHref(text).has_value());
    }
    CHECK_FALSE(citations::parseHref(std::string_view("page:1\0", 7)).has_value());
}

TEST_CASE("parseHref does not read past the end of its view")
{
    const auto target = citations::parseHref(std::string_view("page:123").substr(0, 6));
    REQUIRE(target.has_value());
    CHECK(target->page == 1);
}
