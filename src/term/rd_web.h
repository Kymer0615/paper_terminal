// Web pages for the browser ("web"): URL handling and HTML / plain text -> rd_doc documents with a
// link table. No networking here (web.cpp fetches); this part also builds on a computer for the
// host-side tests.
#pragma once

#include <string>

#include "rd_doc.h"

namespace rd {

// Absolute URL of `href` on the page `base`: "https://x/y", "//host/p", "/p", "?q", "#f", "a/../b".
std::string url_resolve(const std::string& base, const std::string& href);
// DuckDuckGo result links ("//duckduckgo.com/l/?uddg=<target>&rut=...") -> the target itself.
std::string url_unwrap(const std::string& url);
std::string url_host(const std::string& url);
// For the request line: no fragment; spaces, quotes and non-ASCII bytes percent-encoded.
std::string url_for_request(const std::string& url);
// What the user typed -> a URL: an address (scheme optional, https:// assumed) or a search.
std::string web_target(const std::string& typed);
std::string search_url(const std::string& words);

struct WebPage {
  std::string url;      // after redirects
  std::string title;
  std::string refresh;  // <meta http-equiv="refresh"> target (absolute), if any
  Buf doc;              // the text (empty for a picture)
  Toc toc;              // headings
  Links links;          // hrefs resolved to absolute URLs
  Buf picture;          // JPEG / PNG bytes when the response was a picture
};

// The fetched bytes (NUL-terminated, as Buf leaves room for) -> page. `content_type` is the
// response header (its charset wins over <meta charset>). GBK / GB2312 / GB18030 and
// ISO-8859-1 / Windows-1252 are converted; undeclared bytes that are not UTF-8 are taken as GBK.
bool web_html(Buf& raw, const std::string& content_type, WebPage& page);
bool web_text(Buf& raw, WebPage& page);
// Markdown (a .md address served as text/plain, as raw GitHub files are, or text/markdown):
// headings, lists, tables ... with followable links.
bool web_markdown(Buf& raw, const std::string& content_type, WebPage& page);
bool is_markdown(const std::string& url, const std::string& content_type);
// A Markdown file's page on github.com (".../blob/<ref>/x.md") -> the file itself on
// raw.githubusercontent.com; any other URL as it is.
std::string github_raw(const std::string& url);
// A page with a heading and a message (errors, "not supported" ...); `detail` is plain text.
void web_message(WebPage& page, const std::string& title, const std::string& detail);

}  // namespace rd
