/*
 * Winter - A lightweight text editor
 * Copyright (C) 2026 Jessica Price
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program. If not, see <https://www.gnu.org/licenses/>.
 */

#include "edit.hpp"

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "columns.hpp"
#include "comment.hpp"
#include "core.hpp"
#include "editor.hpp"
#include "fold_buf.hpp"
#include "grapheme.hpp"
#include "indent.hpp"
#include "keys.hpp"
#include "motion.hpp"
#include "num.hpp"
#include "options.hpp"
#include "piece.hpp"
#include "syntax.hpp"
#include "utf8.hpp"

namespace {
std::vector<std::string> g_replaced;
std::string g_pending;
size_t g_ai = SIZE_MAX;
std::string g_ai_text;
}  // namespace

// edits
void editor_insert_char(int c) {
    g_ai = SIZE_MAX;
    const char ch = static_cast<char>(c);
    E.buf().pt.insert(cursor_offset(), std::string_view(&ch, 1));
    E.cx++;
}

void editor_insert_tab() {
    g_ai = SIZE_MAX;
    if(!opt_et()) return editor_insert_char('\t');
    // pad to the next shift-width column, not a fixed 4 spaces
    const int rx = cx_to_rx(E.buf().pt.line_text(E.cy), E.cx);
    const int n = opt_sw() - (rx % opt_sw());
    E.buf().pt.insert(cursor_offset(),
                      std::string(static_cast<size_t>(n), ' '));
    E.cx += n;
}

namespace {

// auto pairs

static char closer_for(char c) {
    switch(c) {
        case '(': return ')';
        case '[': return ']';
        case '{': return '}';
        default: return 0;
    }
}

static bool is_closer(char c) { return c == ')' || c == ']' || c == '}'; }

static bool is_quote(char c) { return c == '"' || c == '\'' || c == '`'; }

static bool is_word(char c) {
    return std::isalnum(static_cast<unsigned char>(c)) || c == '_';
}

using Lit = Syntax::Lit;

constexpr std::string_view kBacktick[] = {
    "javascript", "typescript", "go", "markdown"};

static char opener_for(char c) {
    switch(c) {
        case ')': return '(';
        case ']': return '[';
        case '}': return '{';
        default: return 0;
    }
}

// Is the cursor inside a string/comment? Probes the byte before AND the byte
// after the cursor, so it doesn't depend on exactly where a grammar puts its
// span boundaries (python's string_start/string_end tokens, c's string_content,
// ...). Both bytes must be literal for the cursor to be "inside".
// Comment at end of line is also inside (line comments don't include the \n).
static Lit lit_kind(Buffer& B, size_t off, char next) {
    B.syntax.update(B.pt, B.eol);  // same call indent::from_tree makes
    if(off == 0) return Lit::None;
    const Syntax::LitSpan a = B.syntax.literal_at(off - 1);
    if(a.kind == Lit::None) return Lit::None;
    if(B.syntax.literal_at(off).kind == a.kind) return a.kind;
    return (a.kind == Lit::Comment && next == 0) ? Lit::Comment : Lit::None;
}

// Unescaped `q` count in `before` is odd => we're inside a string of that
// quote kind. Only looks left of the cursor (the old code counted the line).
static bool odd_quotes_before(std::string_view before, char q) {
    int n = 0;
    for(size_t i = 0; i < before.size(); ++i) {
        if(before[i] == '\\') ++i;  // skip the escaped char
        else if(before[i] == q) ++n;
    }
    return n % 2 != 0;
}

// How many `open`s left of the cursor are still unclosed? Scans back up to 64
// lines, counting only brackets in the same kind of context as the cursor.
static int unclosed_before(Buffer& B, char open, char close, Lit here) {
    const size_t cy = static_cast<size_t>(E.cy);
    int depth = 0, unclosed = 0;
    for(size_t l = cy + 1, n = 0; l-- > 0 && n < 64; ++n) {
        const std::string line = B.pt.line_text(l);
        const size_t base = B.pt.line_start(l);
        const size_t end = l == cy ? static_cast<size_t>(E.cx) : line.size();
        for(size_t i = end; i-- > 0;) {
            const char c = line[i];
            if(c != open && c != close) continue;
            if(B.syntax.literal_at(base + i).kind != here) continue;
            if(c == close) ++depth;
            else if(depth > 0) --depth;
            else ++unclosed;
        }
    }
    return unclosed;
}

// How many `close`s in `rest` (text right of the cursor) have no `open` in
// `rest` to pair with, i.e. they belong to something left of the cursor.
static int unmatched_after(std::string_view rest, char open, char close) {
    int depth = 0, n = 0;
    for(const char c : rest) {
        if(c == open) ++depth;
        else if(c == close) {
            if(depth > 0) --depth;
            else ++n;
        }
    }
    return n;
}

// `<` / `>` pairing: c/cpp only after `#include`, html only where a tag can
// start. Text-only checks (no Lit) for skip/backspace, because tree-sitter
// calls `<ab>` a system_lib_string, so `here` would read as String there.

// `before` is `#include ` (any spacing), cursor right after the keyword.
static bool after_include_kw(std::string_view before) {
    size_t i = before.find_first_not_of(" \t");
    if(i == std::string_view::npos || before[i] != '#') return false;
    i = before.find_first_not_of(" \t", i + 1);
    if(i == std::string_view::npos || !before.substr(i).starts_with("include"))
        return false;
    return before.find_first_not_of(" \t", i + 7) == std::string_view::npos;
}

// `#include <vec|` : an unclosed `<` that follows the include keyword.
static bool in_include_angle(std::string_view before) {
    const size_t lt = before.find('<');
    return lt != std::string_view::npos &&
           after_include_kw(before.substr(0, lt)) &&
           before.find('>', lt) == std::string_view::npos;
}

// html and xml share the tag machinery (pairing, auto-close, tag indent).
static bool is_tag_lang(std::string_view lang) {
    return lang == "html" || lang == "xml";
}

// xml has no void or flat tags: `<br>` is an unclosed element there, and
// every tag, `<html>` included, nests its children.
static bool xml_buf() { return E.buf().syntax.lang() == "xml"; }

// `<div cla|` : last `<` on the line has no `>` after it (also covers
// single-line attribute values, which tree-sitter-html doesn't call strings).
static bool in_html_tag(std::string_view before) {
    const size_t lt = before.rfind('<'), gt = before.rfind('>');
    return lt != std::string_view::npos &&
           (gt == std::string_view::npos || gt < lt);
}

// Inside a quoted attribute value? xml allows 'x' as well as "x", so track
// whichever quote opened it (the other one is plain text inside).
static bool in_attr_value(std::string_view tag) {
    char q = 0;
    for(const char c : tag) {
        if(q) {
            if(c == q) q = 0;
        } else if(c == '"' || c == '\'') q = c;
    }
    return q != 0;
}

// Did a `<` sitting right after `before` open a pair (for backspace)?
static bool angle_opened(std::string_view lang, std::string_view before) {
    if(lang == "c" || lang == "cpp") return after_include_kw(before);
    if(is_tag_lang(lang)) return !in_html_tag(before);
    return false;
}

// May a typed `<` pair? `before` is the text left of the cursor.
static bool
angle_can_pair(std::string_view lang, std::string_view before, Lit here) {
    if(lang == "c" || lang == "cpp")
        return here == Lit::None && after_include_kw(before);
    if(is_tag_lang(lang))
        return here != Lit::Comment && angle_opened(lang, before) &&
               (before.empty() || !is_word(before.back()));
    return false;
}

// Should a typed `>` step over an existing `>`?
static bool in_angle(std::string_view lang, std::string_view before) {
    if(lang == "c" || lang == "cpp") return in_include_angle(before);
    return false;  // html/xml: handled (with the auto-close) in editor_type_char
}

// python string prefixes (r f b u rb br fr rf, any case) and C/C++ ones
// (R L u U u8 + R combos). Only matters for ', since " always pairs.
static bool is_str_prefix(std::string_view lang, std::string_view w) {
    if(lang == "python") {
        std::string s(w);
        for(char& ch : s)
            ch =
                static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        constexpr std::string_view k[] = {
            "r", "f", "b", "u", "rb", "br", "fr", "rf"};
        return std::ranges::find(k, std::string_view(s)) != std::end(k);
    }
    if(lang == "c" || lang == "cpp") {
        constexpr std::string_view k[] = {
            "R", "L", "u", "U", "u8", "LR", "uR", "UR", "u8R"};
        return std::ranges::find(k, w) != std::end(k);
    }
    return false;
}

// Per-language / per-context rules for whether a quote is allowed to pair.
static bool
can_pair_quote(char q, std::string_view before, std::string_view lang) {
    if(q == '`')
        return lang.empty() ||
               std::ranges::find(kBacktick, lang) != std::end(kBacktick);
    if(q == '"') return true;         // f"  R"  u8"  all fine
    if(lang == "rust") return false;  // &'a, <'a>
    size_t i = before.size();         // the word right before the cursor
    while(i > 0 && is_word(before[i - 1])) --i;
    const std::string_view word = before.substr(i);
    // don't, 1'000 -> no pair.  f'  b'  u8'  L' -> pair.
    return word.empty() || is_str_prefix(lang, word);
}

// Backspace: `prev` is the char left of the cursor, `next` the one right of
// it, `before` is the text left of `prev`. True only if prev+next is an empty
// pair that prev opened.
static bool is_empty_pair(char prev,
                          char next,
                          std::string_view before,
                          std::string_view lang) {
    if(!next) return false;
    if(prev == '<') return next == '>' && angle_opened(lang, before);
    if(closer_for(prev)) return closer_for(prev) == next;
    if(!is_quote(prev) || prev != next) return false;
    if(!before.empty() && before.back() == '\\') return false;  // \"|"
    // even count to the left => prev opened a string. Odd => prev CLOSED one,
    // so `"a"|"b"` no longer eats both quotes.
    return !odd_quotes_before(before, prev);
}

constexpr std::string_view kElectric[] = {"else",
                                          "elif",
                                          "elseif",
                                          "end",
                                          "until",
                                          "case",
                                          "default",
                                          "catch",
                                          "finally",
                                          "except",
                                          "rescue",
                                          "ensure",
                                          "fi",
                                          "done",
                                          "esac"};

void set_line_indent(const std::string& ws) {
    Buffer& B = E.buf();
    const std::string line = B.pt.line_text(E.cy);
    const std::string_view cur = indent::leading_ws(line);
    if(cur == ws) return;
    const size_t at = B.pt.line_start(E.cy);
    if(!cur.empty()) B.pt.remove(at, cur.size());
    if(!ws.empty()) B.pt.insert(at, ws);
    E.cx += static_cast<int>(ws.size()) - static_cast<int>(cur.size());
}

std::string one_level_less(std::string_view lw) {
    std::string s(lw);
    if(!s.empty() && s.back() == '\t') s.pop_back();
    else
        for(int i = 0; i < opt_sw() && !s.empty() && s.back() == ' '; ++i)
            s.pop_back();
    return s;
}

bool electric_word(std::string_view w) {
    return std::ranges::find(kElectric, w) != std::end(kElectric);
}

void electric_indent() {
    Buffer& B = E.buf();
    const std::string line = B.pt.line_text(E.cy);
    const std::string_view head = std::string_view(line).substr(0, E.cx);
    const std::string_view tok = head.substr(indent::leading_ws(head).size());
    const bool closer = tok.size() == 1 && is_closer(tok[0]);
    const bool lead = closer || tok == "{" || tok == "," || tok == "#";
    // an electric word fires when it completes, and once more on the next
    // keystroke, so `else` then `where` doesn't leave `elsewhere` dedented
    const bool word =
        electric_word(tok) ||
        (!tok.empty() && electric_word(tok.substr(0, tok.size() - 1)));
    if(!lead && !word && !indent::is_label(tok)) return;
    if(const auto t = indent::from_tree(B.indent, B.syntax, B.pt, B.eol, E.cy))
        set_line_indent(*t);
    else if(closer) set_line_indent(one_level_less(indent::leading_ws(head)));
}

// ---- html tags ----

static bool tag_char(char c) {
    return std::isalnum(static_cast<unsigned char>(c)) || c == '-' ||
           c == ':' || c == '_' || c == '.';
}

static bool is_void_tag(std::string_view name) {
    if(xml_buf()) return false;
    constexpr std::string_view k[] = {"area",
                                      "base",
                                      "br",
                                      "col",
                                      "embed",
                                      "hr",
                                      "img",
                                      "input",
                                      "link",
                                      "meta",
                                      "param",
                                      "source",
                                      "track",
                                      "wbr"};
    std::string s(name);
    for(char& ch : s)
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    return std::ranges::find(k, std::string_view(s)) != std::end(k);
}

// Tags whose children stay flush with them (`<html>` -> `<head>` at the same
// column). Neither the open nor the close tag changes the indent.
static bool is_flat_tag(std::string_view name) {
    if(xml_buf()) return false;
    std::string s(name);
    for(char& ch : s)
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    return s == "html";
}

// Name of the start tag in `tag` ("<div class=x", no '>'). Empty for closing,
// self-closing, void and `<!...>` / `<?...>` tags: nothing to close there.
static std::string html_open_name(std::string_view tag) {
    if(tag.size() < 2 || tag[0] != '<' ||
       !std::isalpha(static_cast<unsigned char>(tag[1])))
        return {};
    size_t i = 1;
    while(i < tag.size() && tag_char(tag[i])) ++i;
    const std::string_view name = tag.substr(1, i - 1);
    if(tag.back() == '/' || is_void_tag(name)) return {};
    return std::string(name);
}

// Opening minus closing tags in `s` (one line, up to the cursor). Doesn't
// need the tree, so unclosed <html>/<head> and the doctype can't confuse it.
static int html_net_opens(std::string_view s) {
    int net = 0;
    for(size_t i = 0; (i = s.find('<', i)) != std::string_view::npos;) {
        if(s.substr(i).starts_with("<!--")) {
            const size_t e = s.find("-->", i + 4);
            if(e == std::string_view::npos) break;
            i = e + 3;
            continue;
        }
        if(s.substr(i).starts_with("<![CDATA[")) {
            const size_t e = s.find("]]>", i + 9);
            if(e == std::string_view::npos) break;
            i = e + 3;
            continue;
        }
        const size_t e = s.find('>', i);
        if(e == std::string_view::npos) break;
        const std::string_view tag = s.substr(i, e - i);
        if(tag.size() > 2 && tag.starts_with("</") &&
           std::isalpha(static_cast<unsigned char>(tag[2]))) {
            size_t n = 2;
            while(n < tag.size() && tag_char(tag[n])) ++n;
            if(!is_flat_tag(tag.substr(2, n - 2))) --net;
        } else if(const std::string name = html_open_name(tag);
                  !name.empty() && !is_flat_tag(name))
            ++net;
        i = e + 1;
    }
    return net;
}

// Indent for the line after `before` (html only): same as this line, one
// deeper if it leaves a tag open.
static std::optional<std::string> html_nl_indent(std::string_view before) {
    if(!is_tag_lang(E.buf().syntax.lang())) return std::nullopt;
    std::string ws(indent::leading_ws(before));
    if(html_net_opens(before) > 0) ws += indent::unit();
    return ws;
}

// `<div>|</div>`: `before` ends in a start tag and the closer for that same
// tag is the next thing after the cursor. Works for flat tags like <html> too.
static bool html_tag_pair(std::string_view before, std::string_view rest) {
    const size_t last = before.find_last_not_of(" \t");
    if(last == std::string_view::npos || before[last] != '>') return false;
    const size_t lt = before.rfind('<', last);
    if(lt == std::string_view::npos) return false;
    const std::string name = html_open_name(before.substr(lt, last - lt));
    return !name.empty() && rest.starts_with("</" + name);
}

}  // namespace

void editor_strip_autoindent() {
    Buffer& B = E.buf();
    const size_t l = std::exchange(g_ai, SIZE_MAX);
    const std::string lead = std::exchange(g_ai_text, {});
    if(l == SIZE_MAX || l >= B.pt.line_count()) return;
    const std::string t = B.pt.line_text(l);
    if(t.empty() || t.find_first_not_of(" \t") != std::string::npos ||
       t != lead)
        return;
    B.pt.remove(B.pt.line_start(l), t.size());
    if(static_cast<size_t>(E.cy) == l) E.cx = 0;
}

void editor_insert_newline() {
    Buffer& B = E.buf();
    const std::string line = B.pt.line_text(E.cy);
    const size_t cx = static_cast<size_t>(E.cx);
    const std::string_view before = std::string_view(line).substr(0, cx);
    const std::string_view after = std::string_view(line).substr(cx);
    const auto cc = comment_continue(E.cy, cx, false);
    const std::string base(indent::leading_ws(before));
    const size_t last = before.find_last_not_of(" \t");
    const char prev = last == std::string_view::npos ? 0 : before[last];

    // cursor sat in pure whitespace: don't leave trailing whitespace behind
    if(last == std::string_view::npos && cx > 0) {
        B.pt.remove(cursor_offset() - cx, cx);
        E.cx = 0;
    }

    if(cc && cc->lone && last != std::string_view::npos) {
        if(const size_t tw = before.size() - (last + 1)) {
            B.pt.remove(cursor_offset() - tw, tw);
            E.cx -= static_cast<int>(tw);
        }
    }

    // whitespace right after cursor is replaced by indent
    if(const size_t lw = indent::leading_ws(after).size())
        B.pt.remove(cursor_offset(), lw);

    const char cl = cc ? '\0' : closer_for(prev);
    const auto hn = cc ? std::optional<std::string>{} : html_nl_indent(before);
    const std::string_view rest =
        after.substr(indent::leading_ws(after).size());
    const bool tag_split = hn && html_tag_pair(before, rest);
    const bool split = tag_split || (cl && rest.starts_with(cl));
    B.pt.insert(cursor_offset(), split ? "\n\n" : "\n");
    E.cy++;
    auto ws = [&](size_t l, const std::string& fallback) {
        const auto t = indent::from_tree(B.indent, B.syntax, B.pt, B.eol, l);
        return t ? *t : fallback;
    };
    const std::string mid =
        cc ? cc->prefix
           : ws(E.cy, hn ? *hn : indent::for_newline(before));
    const std::string close = split ? ws(E.cy + 1, base) : std::string{};
    if(split) B.pt.insert(B.pt.line_start(E.cy + 1), close);
    B.pt.insert(B.pt.line_start(E.cy), mid);
    g_ai = mid.empty() ? SIZE_MAX : static_cast<size_t>(E.cy);
    g_ai_text = cc ? mid : std::string{};
    E.cx = static_cast<int>(mid.size());
}

// typing a printable ascii char in insert mode
void editor_type_char(int c) {
    g_ai = SIZE_MAX;
    const char ch = static_cast<char>(c);
    Buffer& B = E.buf();
    const std::string line = B.pt.line_text(E.cy);
    const size_t cx = static_cast<size_t>(E.cx);
    const std::string_view before = std::string_view(line).substr(0, cx);
    const std::string_view after = std::string_view(line).substr(cx);
    const char prev = cx > 0 ? line[cx - 1] : 0;
    const char next = cx < line.size() ? line[cx] : 0;
    const Lit here = lit_kind(B, cursor_offset(), next);
    if(next == ch) {
        const bool skip =
            is_closer(ch)  ? unclosed_before(B, opener_for(ch), ch, here)
            : is_quote(ch) ? prev != '\\' && odd_quotes_before(before, ch)
            : ch == '>'    ? in_angle(B.syntax.lang(), before)
                           : false;
        if(skip) {
            E.cx++;
            return;
        }
    }

    // html/xml: `>` finishes a tag. Steps over an auto-paired `>`, and for a named
    // non-void start tag adds `</name>` after the cursor. A `</x` that is the
    // first thing on its line dedents one level.
    if(ch == '>' && here != Lit::Comment && is_tag_lang(B.syntax.lang()) &&
       in_html_tag(before)) {
        const size_t lt = before.rfind('<');
        const std::string_view tag = before.substr(lt);
        if(!in_attr_value(tag)) {  // not a `>` inside an attribute
            if(next == '>') E.cx++;
            else editor_insert_char(c);
            const std::string name = html_open_name(tag);
            const std::string_view rest = next == '>' ? after.substr(1) : after;
            const size_t nz = rest.find_first_not_of(" \t");
            const bool room = nz == std::string_view::npos || rest[nz] == '<';
            const std::string cl = "</" + name + ">";
            if(!name.empty() && room && rest.find(cl) == std::string_view::npos)
                B.pt.insert(cursor_offset(), cl);
            if(indent::leading_ws(before).size() == lt) {
                const auto t = indent::from_tree(B.indent, B.syntax, B.pt,
                                                 B.eol, E.cy);
                if(t) set_line_indent(*t);
                else if(tag.starts_with("</"))
                    set_line_indent(one_level_less(before.substr(0, lt)));
            }
            return;
        }
    }

    // electric dedent: a closer on a whitespace-only line pulls back one level
    if(is_closer(ch)) {
        editor_insert_char(c);
        electric_indent();
        return;
    }

    // only pair when what follows can't be part of the thing we're opening;
    // another opener counts as room, so foo(|[ pairs
    // html: `<meta charset=|>` has the paired `>` (or `/>`) right after the
    // cursor; that's room for a quote
    const bool tag_edge = (next == '>' || next == '/') &&
                          is_tag_lang(B.syntax.lang()) && in_html_tag(before);
    const bool room = tag_edge || next == 0 || next == ' ' || next == '\t' ||
                      next == ',' || next == ';' || is_closer(next) ||
                      closer_for(next) != 0;
    if(const char cl = closer_for(ch)) {
        // never in strings; fine in code and comments. The spare-closer check
        // now only looks right of the cursor.
        const bool pair =
            room && here != Lit::String &&
            unmatched_after(after, ch, cl) <= unclosed_before(B, ch, cl, here);
        E.buf().pt.insert(cursor_offset(),
                          pair ? std::string{ch, cl} : std::string{ch});
        E.cx++;
        if(ch == '{') electric_indent();
        return;
    }

    if(ch == '<' && room && angle_can_pair(B.syntax.lang(), before, here)) {
        E.buf().pt.insert(cursor_offset(), "<>");
        E.cx++;
        return;
    }

    if(is_quote(ch)) {
        // never in strings or comments, never after a backslash, never when
        // an odd quote to the left means this one closes something
        const bool pair = room && here == Lit::None && prev != ch &&
                          prev != '\\' && !odd_quotes_before(before, ch) &&
                          can_pair_quote(ch, before, B.syntax.lang());
        if(pair) {
            E.buf().pt.insert(cursor_offset(), std::string{ch, ch});
            E.cx++;
        } else editor_insert_char(c);
        return;
    }
    editor_insert_char(c);
    if(is_word(ch) || ch == ':' || ch == '#' || ch == ',') electric_indent();
}

void editor_open_below() {
    Buffer& B = E.buf();
    E.cy = B.folds.end_of(E.cy);  // on a closed fold: after its last line
    const std::string cur = B.pt.line_text(E.cy);
    const auto cc = comment_continue(E.cy, cur.size(), false);
    const std::string heur = indent::for_newline(cur);
    B.pt.insert(B.pt.line_end(E.cy), "\n");
    E.cy++;
    const auto t = indent::from_tree(B.indent, B.syntax, B.pt, B.eol, E.cy);
    const auto hn = cc ? std::optional<std::string>{} : html_nl_indent(cur);
    const std::string ws = cc ? cc->prefix : (t ? *t : hn ? *hn : heur);
    B.pt.insert(B.pt.line_start(E.cy), ws);
    g_ai = ws.empty() ? SIZE_MAX : static_cast<size_t>(E.cy);
    g_ai_text = cc ? ws : std::string{};
    E.cx = static_cast<int>(ws.size());
}

void editor_open_above() {
    Buffer& B = E.buf();
    const std::string cur = B.pt.line_text(E.cy);
    const auto cc = comment_continue(E.cy, cur.size(), true);
    const std::string heur = indent::for_open_above(cur);
    B.pt.insert(E.cy > 0 ? B.pt.line_end(E.cy - 1) : 0, "\n");
    const auto t = indent::from_tree(B.indent, B.syntax, B.pt, B.eol, E.cy);
    const std::string ws = cc ? cc->prefix : (t ? *t : heur);
    B.pt.insert(B.pt.line_start(E.cy), ws);
    if(cc) {
        g_ai = static_cast<size_t>(E.cy);
        g_ai_text = ws;
    }
    E.cx = static_cast<int>(ws.size());
}

void editor_indent_blank_line(std::string_view fallback) {
    Buffer& B = E.buf();
    const auto t = indent::from_tree(B.indent, B.syntax, B.pt, B.eol, E.cy);
    const std::string ws = t ? *t : std::string(fallback);
    if(!ws.empty()) B.pt.insert(B.pt.line_start(E.cy), ws);
    g_ai = ws.empty() ? SIZE_MAX : static_cast<size_t>(E.cy);
    E.cx = static_cast<int>(ws.size());
}

void editor_delete_char() {
    const size_t pos = cursor_offset();
    if(pos == 0) return;
    if(E.cx > 0) {
        const std::string line = E.buf().pt.line_text(E.cy);
        const char next = E.cx < static_cast<int>(line.size()) ? line[E.cx] : 0;
        if(is_empty_pair(line[E.cx - 1],
                         next,
                         std::string_view(line).substr(0, E.cx - 1),
                         E.buf().syntax.lang())) {  // (|) -> |
            E.buf().pt.remove(pos - 1, 2);
            E.cx--;
            return;
        }
        const int from = static_cast<int>(gr_prev(line, E.cx));
        E.buf().pt.remove(pos - (E.cx - from), E.cx - from);
        E.cx = from;
    } else {
        const int prev_len = static_cast<int>(line_len(E.cy - 1));
        E.buf().pt.remove(pos - 1, 1);
        E.cy--;
        E.cx = prev_len;
    }
}

size_t word_back_stop(std::string_view line, size_t pos) {
    const auto cls = [&](size_t k) {
        const auto c = static_cast<unsigned char>(line[k - 1]);
        if(c == ' ' || c == '\t') return 0;
        return (c >= 0x80 || std::isalnum(c) || c == '_') ? 1 : 2;
    };
    size_t i = pos;
    while(i > 0 && cls(i) == 0) --i;
    if(i == 0) return 0;
    const int c = cls(i);
    while(i > 0 && cls(i) == c) --i;
    return i;
}

void editor_delete_word_back() {
    const size_t pos = cursor_offset();
    if(pos == 0) return;
    if(E.cx == 0) return editor_delete_char();
    const size_t i =
        word_back_stop(E.buf().pt.line_text(E.cy), static_cast<size_t>(E.cx));
    const size_t n = static_cast<size_t>(E.cx) - i;
    E.buf().pt.remove(pos - n, n);
    E.cx = i;
}

size_t word_fwd_stop(std::string_view line, size_t pos) {
    const auto cls = [&](size_t k) {
        const auto c = static_cast<unsigned char>(line[k]);
        if(c == ' ' || c == '\t') return 0;
        return (c >= 0x80 || std::isalnum(c) || c == '_') ? 1 : 2;
    };
    const size_t n = line.size();
    size_t i = pos;
    while(i < n && cls(i) == 0) ++i;
    if(i == n) return n;
    const int c = cls(i);
    while(i < n && cls(i) == c) ++i;
    return i;
}

void editor_delete_word_forward() {
    const std::string line = E.buf().pt.line_text(E.cy);
    if(E.cx >= static_cast<int>(line.size())) return editor_delete_forward();
    const size_t to = word_fwd_stop(line, static_cast<size_t>(E.cx));
    E.buf().pt.remove(cursor_offset(), to - static_cast<size_t>(E.cx));
}

void editor_kill_to_bol() {
    if(E.cx == 0) return;
    const size_t n = static_cast<size_t>(E.cx);
    E.buf().pt.remove(cursor_offset() - n, n);
    E.cx = 0;
}

void editor_kill_to_eol() {
    const int len = static_cast<int>(line_len(E.cy));
    if(E.cx >= len) return editor_delete_forward();
    E.buf().pt.remove(cursor_offset(), static_cast<size_t>(len - E.cx));
}

void replace_reset() {
    g_replaced.clear();
    g_pending.clear();
}

void replace_char_at_cursor(int count, std::string_view ch) {
    PieceTable& pt = E.buf().pt;
    const std::string line = pt.line_text(E.cy);
    const size_t n = static_cast<size_t>(std::max(count, 1));
    const size_t start = static_cast<size_t>(E.cx);
    size_t end = start;
    for(size_t i = 0; i < n; ++i) {
        if(end >= line.size()) return;
        end = gr_next(line, end);
    }
    std::string rep;
    for(size_t i = 0; i < n; ++i) rep += ch;
    const size_t at = cursor_offset();
    PieceTable::Group g(pt);
    pt.remove(at, end - start);
    pt.insert(at, rep);
    E.cx = static_cast<int>(start + rep.size() - ch.size());
    E.want_rx = cx_to_rx(pt.line_text(E.cy), E.cx);
}

bool bump_number_at_cursor(int64_t delta, bool int_only) {
    PieceTable& pt = E.buf().pt;
    const std::string line = pt.line_text(E.cy);
    const auto ed =
        num::bump(line,
                  static_cast<size_t>(E.cx),
                  delta,
                  {.formats = opts.numformats, .int_only = int_only});
    if(!ed) return false;
    const size_t at = pt.line_start(E.cy) + ed->start;
    {
        PieceTable::Group g(pt);
        pt.remove(at, ed->len);
        pt.insert(at, ed->text);
    }
    E.cx = static_cast<int>(ed->cursor);
    E.want_rx = cx_to_rx(pt.line_text(E.cy), E.cx);
    return true;
}

// A-a / A-x: bump just the digit under the cursor, wrapping 9 <-> 0
bool bump_digit_at_cursor(int64_t delta) {
    PieceTable& pt = E.buf().pt;
    const std::string line = pt.line_text(E.cy);
    const size_t col = static_cast<size_t>(E.cx);
    if(col >= line.size() || line[col] < '0' || line[col] > '9') return false;
    int64_t d = (line[col] - '0' + delta) % 10;
    if(d < 0) d += 10;
    const std::string text(1, static_cast<char>('0' + d));
    if(text[0] != line[col]) {
        const size_t at = pt.line_start(E.cy) + col;
        PieceTable::Group g(pt);
        pt.remove(at, 1);
        pt.insert(at, text);
    }
    return true;
}

void bump_numbers_in_range(
    size_t start, size_t end, bool linewise, int64_t delta, bool progressive) {
    PieceTable& pt = E.buf().pt;
    const size_t l0 = pt.line_of(start);
    const size_t l1 = pt.line_of(end > start ? end - 1 : start);
    // columns computed before any edit so they remain valid
    const size_t first_col = linewise ? 0 : start - pt.line_start(l0);
    const size_t last_end =
        linewise ? static_cast<size_t>(-1) : end - pt.line_start(l1);
    PieceTable::Group g(pt);
    int64_t step = delta;
    for(size_t l = l0; l <= l1; ++l) {
        const std::string line = pt.line_text(l);
        num::Opts o{.formats = opts.numformats};
        if(l == l1) o.max_start = last_end;
        const auto ed = num::bump(line, l == l0 ? first_col : 0, step, o);
        if(!ed) continue;
        const size_t at = pt.line_start(l) + ed->start;  // fresh line each time
        pt.remove(at, ed->len);
        pt.insert(at, ed->text);
        if(progressive) step += delta;  // g<C-a>: +1/+2/+3 down the lines
    }
}

static char swap_case_ascii(char c) {
    if(c >= 'a' && c <= 'z') return static_cast<char>(c - 'a' + 'A');
    if(c >= 'A' && c <= 'Z') return static_cast<char>(c - 'A' + 'a');
    return c;
}

void toggle_case_at_cursor(int count) {
    PieceTable& pt = E.buf().pt;
    const std::string line = pt.line_text(E.cy);
    const size_t start = static_cast<size_t>(E.cx);
    if(start >= line.size()) return;
    const size_t n = static_cast<size_t>(std::max(count, 1));
    size_t end = start;
    for(size_t i = 0; i < n && end < line.size(); ++i) end = gr_next(line, end);
    std::string text = line.substr(start, end - start);
    for(char& ch : text) ch = swap_case_ascii(ch);
    if(text != std::string_view(line).substr(start, end - start)) {
        const size_t at = cursor_offset();
        PieceTable::Group g(pt);
        pt.remove(at, end - start);
        pt.insert(at, text);
    }
    E.cx = static_cast<int>(end < line.size() ? end : gr_prev(line, end));
    E.want_rx = cx_to_rx(pt.line_text(E.cy), E.cx);
}

void toggle_case_in_range(size_t start, size_t end, bool linewise) {
    PieceTable& pt = E.buf().pt;
    const size_t l0 = pt.line_of(start);
    const size_t l1 = pt.line_of(end > start ? end - 1 : start);
    const size_t first_col = linewise ? 0 : start - pt.line_start(l0);
    const size_t last_end =
        linewise ? static_cast<size_t>(-1) : end - pt.line_start(l1);
    PieceTable::Group g(pt);
    for(size_t l = l0; l <= l1; ++l) {
        const std::string line = pt.line_text(l);
        const size_t a = l == l0 ? first_col : 0;
        const size_t b =
            l == l1 ? std::min(last_end, line.size()) : line.size();
        if(a >= b) continue;
        std::string text = line.substr(a, b - a);
        for(char& ch : text) ch = swap_case_ascii(ch);
        if(text == std::string_view(line).substr(a, b - a)) continue;
        const size_t at = pt.line_start(l) + a;
        pt.remove(at, b - a);
        pt.insert(at, text);
    }
}

static bool ends_with_sv(std::string_view s, std::string_view t) {
    return s.size() >= t.size() && s.substr(s.size() - t.size()) == t;
}

static std::string_view join_glue(std::string_view a, std::string_view b) {
    if(a.empty() || b.empty()) return {};
    if(a.back() == '(' || a.back() == '[' || ends_with_sv(a, "->") ||
       ends_with_sv(a, "::"))
        return {};
    const char c = b[0];
    if(c == ')' || c == ']' || c == ',' || c == ';') return {};
    if(b.substr(0, 2) == "->" || b.substr(0, 2) == "::") return {};
    if(c == '.' && b.size() > 1 &&
       (std::isalpha(static_cast<unsigned char>(b[1])) || b[1] == '_'))
        return {};
    return " ";
}

void join_lines(size_t first, size_t joins) {
    PieceTable& pt = E.buf().pt;
    if(first + 1 >= pt.line_count()) return;
    joins = std::min(joins, pt.line_count() - 1 - first);
    if(joins == 0) return;

    size_t cursor = 0;
    {
        PieceTable::Group g(pt);
        for(size_t k = 0; k < joins; ++k) {
            const std::string a = pt.line_text(first);
            const std::string b = pt.line_text(first + 1);
            size_t ae = a.find_last_not_of(" \t");
            ae = ae == std::string::npos ? 0 : ae + 1;
            size_t bs = b.find_first_not_of(" \t");
            if(bs == std::string::npos) bs = b.size();
            const std::string_view glue =
                join_glue(std::string_view(a).substr(0, ae),
                          std::string_view(b).substr(bs));
            const size_t at = pt.line_start(first) + ae;
            pt.remove(at, (a.size() - ae) + 1 + bs);
            if(!glue.empty()) pt.insert(at, glue);
            cursor = at;
        }
    }
    set_cursor_offset(motion::clamp_normal(pt, cursor));
    E.want_rx = cx_to_rx(pt.line_text(E.cy), E.cx);
}

bool replace_key(int c) {
    PieceTable& pt = E.buf().pt;
    if(c == BACKSPACE || c == CTRL_KEY('h')) {
        g_pending.clear();
        const std::string line = pt.line_text(E.cy);
        const size_t cx = static_cast<size_t>(E.cx);
        const size_t prev = gr_prev(line, cx);
        if(g_replaced.empty()) {
            E.cx = static_cast<int>(prev);
            return true;
        }
        const std::string old = std::move(g_replaced.back());
        g_replaced.pop_back();
        E.cx = static_cast<int>(prev);
        pt.remove(cursor_offset(), cx - prev);
        if(!old.empty()) pt.insert(cursor_offset(), old);
        return true;
    }
    std::string ch;
    if(c >= 32 && c < 127) {
        ch.assign(1, static_cast<char>(c));
    } else if(c >= 0x80 && c < 0x100) {
        g_pending += static_cast<char>(c);
        if(g_pending.size() < utf8_seq_len(g_pending[0])) return true;
        ch = std::move(g_pending);
        g_pending.clear();
    } else {
        replace_reset();
        return false;
    }
    const std::string line = pt.line_text(E.cy);
    const size_t cx = static_cast<size_t>(E.cx);
    std::string old;
    if(cx < line.size()) {
        const size_t n = gr_next(line, cx) - cx;
        old = line.substr(cx, n);
        pt.remove(cursor_offset(), n);
    }
    g_replaced.push_back(std::move(old));
    pt.insert(cursor_offset(), ch);
    E.cx += static_cast<int>(ch.size());
    return true;
}

void editor_paste(std::string text) {
    std::string s;
    s.reserve(text.size());
    for(size_t i = 0; i < text.size(); ++i) {
        if(text[i] != '\r') {
            s += text[i];
            continue;
        }
        s += '\n';
        if(i + 1 < text.size() && text[i + 1] == '\n') ++i;
    }
    if(s.empty()) return;
    if(E.mode == VISUAL) set_mode(NORMAL);
    const bool ins = insertish(E.mode);
    PieceTable::Group g(E.buf().pt);
    size_t at = cursor_offset();
    if(!ins) {
        const std::string line = E.buf().pt.line_text(E.cy);
        if(E.cx < static_cast<int>(line.size()))
            at += gr_next(line, static_cast<size_t>(E.cx)) -
                  static_cast<size_t>(E.cx);
    }
    const bool bol = at == E.buf().pt.line_start(E.buf().pt.line_of(at));
    const auto anchor = indent::paste_anchor(E.buf().pt, at);
    E.buf().pt.insert(at, s);
    PieceTable& pt = E.buf().pt;
    const size_t end = at + s.size();
    const size_t l0 = pt.line_of(at), l1 = pt.line_of(end);
    const size_t tail = pt.line_end(l1) - end;
    if(opts.paste_indent && !bol && l1 > l0) {
        const size_t last = (end == pt.line_start(l1)) ? l1 - 1 : l1;
        indent::shift_block(E.buf().syntax, pt, E.buf().eol, l0, last, anchor);
    }
    set_cursor_offset(pt.line_end(l1) - tail);
    const std::string line = E.buf().pt.line_text(E.cy);
    if(!ins && E.cx > 0)
        E.cx = static_cast<int>(gr_prev(line, static_cast<size_t>(E.cx)));
    E.want_rx = cx_to_rx(line, E.cx);
}

void editor_delete_forward() {
    const std::string line = E.buf().pt.line_text(E.cy);
    const size_t pos = cursor_offset();
    if(E.cx < static_cast<int>(line.size())) {
        const int to = static_cast<int>(gr_next(line, E.cx));
        E.buf().pt.remove(pos, static_cast<size_t>(to - E.cx));
    } else if(E.cy < E.num_rows() - 1) {
        E.buf().pt.remove(pos, 1);
    }
}
