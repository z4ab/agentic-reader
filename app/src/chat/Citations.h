#pragma once

#include <optional>
#include <string>
#include <string_view>

// Page citations such as "p. 12" or "pp. 12-14" in a rendered reply. UTF-8.
namespace citations
{

struct Target
{
    int page; // 1-based
};

// The HTML from markdown::toHtml with each citation wrapped in
// <a href="page:N">. All other bytes stay the same. Text in tags and in
// <code>, <pre> and <a> elements is never linked. A range links to its first
// page. Accepts any input, including HTML cut off mid-stream, in linear time.
std::string linkify(std::string_view html);

// The link destination for a target: "page:N".
std::string href(const Target& target);

// The reverse of href. Rejects everything that href does not write for a page
// from 1 to 999999.
std::optional<Target> parseHref(std::string_view href);

} // namespace citations
