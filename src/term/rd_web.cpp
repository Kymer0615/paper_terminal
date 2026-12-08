#include "features.h"
#if PT_VIEW

#include "rd_web.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

#include <algorithm>
#include <vector>

namespace rd {

namespace {

const size_t npos = std::string::npos;

std::string lower(std::string s) {
  for (auto& c : s) c = (char)tolower((uint8_t)c);
  return s;
}

std::string trim(const std::string& s) {
  size_t a = s.find_first_not_of(" \t\r\n"), b = s.find_last_not_of(" \t\r\n");
  return a == npos ? std::string() : s.substr(a, b - a + 1);
}

// scheme = ALPHA *( ALPHA / DIGIT / "+" / "-" / "." ) ":"
bool scheme_end(const std::string& s, size_t& colon) {
  if (s.empty() || !isalpha((uint8_t)s[0])) return false;
  for (size_t i = 1; i < s.size(); ++i) {
    char c = s[i];
    if (c == ':') { colon = i; return true; }
    if (!isalnum((uint8_t)c) && c != '+' && c != '-' && c != '.') return false;
  }
  return false;
}

int hexval(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

std::string pct_decode(const std::string& s) {
  std::string o;
  for (size_t i = 0; i < s.size(); ++i) {
    if (s[i] == '%' && i + 2 < s.size() && hexval(s[i + 1]) >= 0 && hexval(s[i + 2]) >= 0) {
      o += (char)(hexval(s[i + 1]) * 16 + hexval(s[i + 2]));
      i += 2;
    } else {
      o += s[i] == '+' ? ' ' : s[i];
    }
  }
  return o;
}

// "/a/./b/../c" -> "/a/c" (RFC 3986 remove_dot_segments), query and fragment kept as they are.
std::string normalize(const std::string& target) {
  size_t q = target.find_first_of("?#");
  std::string path = target.substr(0, q), tail = q == npos ? std::string() : target.substr(q);
  std::vector<std::string> out;
  bool trailing = false;
  size_t i = path.empty() || path[0] != '/' ? 0 : 1;
  while (i <= path.size()) {
    size_t j = path.find('/', i);
    if (j == npos) j = path.size();
    std::string seg = path.substr(i, j - i);
    bool last = j >= path.size();
    if (seg == ".") {
      trailing = last;
    } else if (seg == "..") {
      if (!out.empty()) out.pop_back();
      trailing = last;
    } else {
      out.push_back(seg);
      trailing = false;
    }
    i = j + 1;
  }
  std::string o = "/";
  for (size_t k = 0; k < out.size(); ++k) {
    if (k) o += '/';
    o += out[k];
  }
  if (trailing && !out.empty()) o += '/';
  return o + tail;
}

// Case-insensitive search for a lowercase ASCII literal in [p, e).
const char* find_ci(const char* p, const char* e, const char* lit) {
  size_t k = strlen(lit);
  for (; p + k <= e; ++p) {
    size_t i = 0;
    while (i < k && tolower((uint8_t)p[i]) == lit[i]) ++i;
    if (i == k) return p;
  }
  return nullptr;
}

// Attribute of the tag [t, gt): name matched case-insensitively, quoted or bare value.
std::string tag_attr(const char* t, const char* gt, const char* name) {
  size_t k = strlen(name);
  for (const char* p = t + 1; p + k < gt; ++p) {
    if (!isspace((uint8_t)p[-1])) continue;
    size_t i = 0;
    while (i < k && tolower((uint8_t)p[i]) == name[i]) ++i;
    if (i < k) continue;
    const char* q = p + k;
    while (q < gt && isspace((uint8_t)*q)) ++q;
    if (q >= gt || *q != '=') continue;
    ++q;
    while (q < gt && isspace((uint8_t)*q)) ++q;
    if (q < gt && (*q == '"' || *q == '\'')) {
      char quote = *q++;
      const char* end = (const char*)memchr(q, quote, gt - q);
      return std::string(q, end ? end : gt);
    }
    const char* end = q;
    while (end < gt && !isspace((uint8_t)*end) && *end != '/') ++end;
    return std::string(q, end);
  }
  return std::string();
}

// HTML text (title, attribute) -> plain UTF-8 on one line.
std::string html_plain(const std::string& html) {
  Buf b;
  html_to_doc(html.c_str(), html.size(), b);
  std::string o;
  for (size_t i = 0; i < b.n; ++i) {
    char c = b.p[i];
    if ((uint8_t)c < 0x20) { if (!o.empty() && o.back() != ' ') o += ' '; continue; }
    o += c;
  }
  return trim(o);
}

std::string charset_of(const std::string& content_type, const char* s, size_t n) {
  std::string ct = lower(content_type);
  size_t k = ct.find("charset=");
  std::string cs;
  if (k != npos) {
    cs = ct.substr(k + 8);
  } else {  // <meta charset="gbk"> or <meta http-equiv="Content-Type" content="text/html; charset=gb2312">
    const char* e = s + std::min<size_t>(n, 8192);
    const char* p = find_ci(s, e, "charset");
    if (p) {
      p += 7;
      while (p < e && (*p == ' ' || *p == '=' || *p == '"' || *p == '\'')) ++p;
      const char* q = p;
      while (q < e && (isalnum((uint8_t)*q) || *q == '-' || *q == '_')) ++q;
      cs = lower(std::string(p, q));
    }
  }
  size_t end = cs.find_first_of(" ;\"'");
  if (end != npos) cs.resize(end);
  return cs;
}

bool is_gbk(const std::string& cs) {
  return cs == "gbk" || cs == "gb2312" || cs == "gb18030" || cs == "x-gbk" || cs == "cp936" || cs == "euc-cn" ||
         cs == "hz-gb-2312";
}

bool is_latin1(const std::string& cs) {
  return cs == "iso-8859-1" || cs == "windows-1252" || cs == "latin1" || cs == "iso-8859-15" || cs == "cp1252" ||
         cs == "us-ascii" || cs == "ascii";
}

// Converts `raw` to UTF-8 in place when it is in another charset; keeps it NUL-terminated.
void to_utf8(Buf& raw, const std::string& cs) {
  bool gbk = is_gbk(cs), latin = is_latin1(cs);
  if (!gbk && !latin && (cs.empty() || cs == "utf-8" || cs == "utf8") && !is_utf8(raw.p, raw.n)) gbk = cs.empty();
  if (gbk || latin) {
    Buf conv;
    conv.limit = raw.limit * 2;
    if (gbk) gbk_to_utf8(raw.p, raw.n, conv);
    else latin1_to_utf8(raw.p, raw.n, conv);
    if (!conv.overflow) raw.swap(conv);
  }
  if (raw.put('\0')) --raw.n;
}

}  // namespace

std::string url_host(const std::string& url) {
  size_t s = url.find("://");
  if (s == npos) return std::string();
  s += 3;
  size_t e = url.find_first_of("/?#", s);
  std::string h = url.substr(s, e == npos ? npos : e - s);
  size_t at = h.rfind('@');
  if (at != npos) h = h.substr(at + 1);
  size_t colon = h.find(':');
  if (colon != npos) h.resize(colon);
  return lower(h);
}

std::string url_for_request(const std::string& url) {
  static const char* hex = "0123456789ABCDEF";
  std::string o;
  for (char ch : url.substr(0, url.find('#'))) {
    uint8_t c = (uint8_t)ch;
    if (c <= 0x20 || c >= 0x7F || c == '"' || c == '<' || c == '>' || c == '\\' || c == '^' || c == '`' ||
        c == '{' || c == '|' || c == '}') {
      o += '%';
      o += hex[c >> 4];
      o += hex[c & 15];
    } else {
      o += (char)c;
    }
  }
  return o;
}

std::string url_resolve(const std::string& base, const std::string& href0) {
  std::string href;
  for (char c : trim(href0))
    if (c != '\n' && c != '\r' && c != '\t') href += c;
  size_t colon;
  if (scheme_end(href, colon)) return href;
  size_t bc;
  if (!scheme_end(base, bc)) return href;
  std::string scheme = base.substr(0, bc);
  size_t as = bc + 1, ps = as;
  std::string auth;
  if (base.compare(as, 2, "//") == 0) {
    size_t ae = base.find_first_of("/?#", as + 2);
    if (ae == npos) ae = base.size();
    auth = base.substr(as, ae - as);
    ps = ae;
  }
  std::string rest = base.substr(ps);
  std::string nofrag = rest.substr(0, rest.find('#'));
  std::string path = nofrag.substr(0, nofrag.find('?'));
  std::string origin = scheme + ":" + auth;
  if (href.empty()) return origin + nofrag;
  if (href.compare(0, 2, "//") == 0) return scheme + ":" + href;
  if (href[0] == '#') return origin + nofrag + href;
  if (href[0] == '?') return origin + (path.empty() ? "/" : path) + href;
  if (href[0] == '/') return origin + normalize(href);
  size_t sl = path.rfind('/');
  std::string dir = sl == npos ? std::string("/") : path.substr(0, sl + 1);
  return origin + normalize(dir + href);
}

std::string url_unwrap(const std::string& url) {
  std::string host = url_host(url);
  if (host != "duckduckgo.com" && (host.size() < 15 || host.compare(host.size() - 15, 15, ".duckduckgo.com") != 0)) return url;
  size_t p = url.find("/l/?");
  if (p == npos) return url;
  size_t k = url.find("uddg=", p);
  if (k == npos) return url;
  k += 5;
  size_t e = url.find('&', k);
  std::string target = pct_decode(url.substr(k, e == npos ? npos : e - k));
  return target.compare(0, 7, "http://") == 0 || target.compare(0, 8, "https://") == 0 ? target : url;
}

std::string search_url(const std::string& words) {
  static const char* hex = "0123456789ABCDEF";
  std::string q;
  for (char ch : trim(words)) {
    uint8_t c = (uint8_t)ch;
    if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') q += (char)c;
    else if (c == ' ') q += '+';
    else { q += '%'; q += hex[c >> 4]; q += hex[c & 15]; }
  }
  // The no-JavaScript version: plain HTML results (lite.duckduckgo.com answers bots with a quiz).
  return "https://html.duckduckgo.com/html/?q=" + q;
}

std::string web_target(const std::string& typed) {
  std::string t = trim(typed);
  if (t.empty()) return t;
  std::string l = lower(t);
  if (l.compare(0, 7, "http://") == 0 || l.compare(0, 8, "https://") == 0) return t;
  if (t.find_first_of(" \t") != npos) return search_url(t);
  // A host name (with a dot, or localhost), optionally :port and a path.
  size_t e = t.find_first_of("/?#:");
  std::string host = t.substr(0, e);
  bool ok = !host.empty() && host.back() != '.' && host[0] != '.';
  for (char c : host) ok = ok && (isalnum((uint8_t)c) || c == '.' || c == '-');
  size_t dot = host.rfind('.');
  ok = ok && (lower(host) == "localhost" || (dot != npos && host.size() - dot - 1 >= 2));
  return ok ? "https://" + t : search_url(t);
}

bool web_html(Buf& raw, const std::string& content_type, WebPage& page) {
  to_utf8(raw, charset_of(content_type, raw.p, raw.n));
  const char* s = raw.p ? raw.p : "";
  const char* e = s + raw.n;
  const char* head_end = find_ci(s, s + std::min<size_t>(raw.n, 262144), "<body");
  if (!head_end) head_end = s + std::min<size_t>(raw.n, 65536);
  // <title>
  if (const char* t = find_ci(s, head_end, "<title")) {
    const char* gt = (const char*)memchr(t, '>', e - t);
    const char* end = gt ? find_ci(gt, gt + std::min<size_t>(e - gt, 4096), "</title") : nullptr;
    if (end) page.title = html_plain(std::string(gt + 1, end));
    if (page.title.size() > 200) page.title.resize(200);
  }
  // <base href>, <meta http-equiv="refresh" content="0; url=...">
  std::string base = page.url;
  for (const char* p = s; (p = find_ci(p, head_end, "<base")) != nullptr; ++p) {
    const char* gt = (const char*)memchr(p, '>', head_end - p);
    if (!gt) break;
    std::string h = tag_attr(p, gt, "href");
    if (!h.empty()) { base = url_resolve(page.url, html_plain(h)); break; }
  }
  for (const char* p = s; (p = find_ci(p, head_end, "<meta")) != nullptr; ++p) {
    const char* gt = (const char*)memchr(p, '>', head_end - p);
    if (!gt) break;
    if (lower(tag_attr(p, gt, "http-equiv")) != "refresh") continue;
    std::string c = tag_attr(p, gt, "content");
    if (atoi(c.c_str()) > 5) continue;
    size_t u = lower(c).find("url=");
    if (u == npos) continue;
    std::string target = trim(c.substr(u + 4));
    if (!target.empty() && (target[0] == '\'' || target[0] == '"')) target = target.substr(1, target.size() - 2);
    page.refresh = url_unwrap(url_resolve(base, target));
    break;
  }
  Links found;
  HtmlOptions opt;
  opt.links = &found;
  opt.web = true;
  page.doc.limit = 4u << 20;
  bool ok = html_to_doc(s, raw.n, page.doc, &opt);
  page.links.clear();
  for (int i = 0; i < found.size(); ++i) {
    const Links::L& l = found.at(i);
    std::string abs = url_unwrap(url_resolve(base, found.href(i)));
    page.links.add(l.text, l.mark, l.end, abs.data(), abs.size());
  }
  toc_from_headings(page.doc.p, (uint32_t)page.doc.n, page.toc);
  if (!page.doc.n) {
    web_message(page, page.title.empty() ? url_host(page.url) : page.title,
                "This page has no text that can be shown here. It probably needs JavaScript.");
  }
  return ok;
}

bool web_text(Buf& raw, WebPage& page) {
  page.doc.limit = 4u << 20;
  bool ok = txt_to_doc(raw.p, raw.n, page.doc);
  size_t sl = page.url.find_last_of('/');
  page.title = sl == npos ? page.url : page.url.substr(sl + 1);
  if (page.title.empty()) page.title = page.url;
  toc_from_headings(page.doc.p, (uint32_t)page.doc.n, page.toc);
  if (!page.doc.n) web_message(page, page.title, "(empty)");
  return ok;
}

bool web_markdown(Buf& raw, const std::string& content_type, WebPage& page) {
  to_utf8(raw, charset_of(content_type, raw.p, raw.n));
  Links found;
  page.doc.limit = 4u << 20;
  bool ok = md_to_doc(raw.p ? raw.p : "", raw.n, page.doc, &found);
  page.links.clear();
  for (int i = 0; i < found.size(); ++i) {
    const Links::L& l = found.at(i);
    std::string abs = url_unwrap(url_resolve(page.url, found.href(i)));
    page.links.add(l.text, l.mark, l.end, abs.data(), abs.size());
  }
  toc_from_headings(page.doc.p, (uint32_t)page.doc.n, page.toc);
  // The title: the first heading, else the file name.
  if (page.toc.size()) page.title = page.toc.title(0);
  if (page.title.empty()) {
    size_t sl = page.url.find_last_of('/');
    page.title = sl == npos ? page.url : page.url.substr(sl + 1);
  }
  if (!page.doc.n) web_message(page, page.title, "(empty)");
  return ok;
}

bool is_markdown(const std::string& url, const std::string& content_type) {
  std::string t = lower(content_type);
  if (t.find("markdown") != npos) return true;
  if (!t.empty() && t.compare(0, 10, "text/plain") != 0) return false;
  std::string path = url.substr(0, url.find_first_of("?#"));
  std::string l = lower(path);
  auto ends = [&](const char* x) { size_t n = strlen(x); return l.size() > n && l.compare(l.size() - n, n, x) == 0; };
  return ends(".md") || ends(".markdown");
}

std::string github_raw(const std::string& url) {
  static const char kBlob[] = "https://github.com/";
  if (url.compare(0, sizeof(kBlob) - 1, kBlob) != 0 || !is_markdown(url, "")) return url;
  // github.com/<owner>/<repo>/blob/<ref>/<path> -> raw.githubusercontent.com/<owner>/<repo>/<ref>/<path>
  size_t o = sizeof(kBlob) - 1;
  size_t s1 = url.find('/', o);
  size_t s2 = s1 == npos ? npos : url.find('/', s1 + 1);
  if (s2 == npos || url.compare(s2, 6, "/blob/") != 0) return url;
  std::string rest = url.substr(s2 + 6);
  rest = rest.substr(0, rest.find('#'));
  return "https://raw.githubusercontent.com/" + url.substr(o, s2 - o) + "/" + rest;
}

void web_message(WebPage& page, const std::string& title, const std::string& detail) {
  page.doc.clear();
  page.toc.clear();
  page.links.clear();
  page.title = title;
  page.doc.put(M_HEAD);
  page.doc.put('1');
  page.doc.put(title.data(), title.size());
  page.doc.put('\n');
  size_t i = 0;
  while (i <= detail.size()) {
    size_t j = detail.find('\n', i);
    if (j == npos) j = detail.size();
    std::string line = trim(detail.substr(i, j - i));
    for (auto& c : line)
      if ((uint8_t)c < 0x20) c = ' ';
    if (!line.empty()) {
      page.doc.put(line.data(), line.size());
      page.doc.put('\n');
    }
    i = j + 1;
  }
}

}  // namespace rd

#endif  // PT_VIEW
