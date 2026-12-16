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

#include "indent.hpp"
#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstdlib>
#include <format>
#include <fstream>
#include <initializer_list>
#include <optional>
#include <span>
#include <string_view>
#include <unordered_map>
#include <vector>
#include "columns.hpp"
#include "options.hpp"
#include "piece.hpp"
#include "syntax.hpp"

namespace {
constexpr std::string_view kCHeaders[] = {"if", "for", "while", "else", "do"};
constexpr std::string_view kProbe = "()[]{}\"'/";
constexpr size_t kMaxScan = 500;

struct Rules {
    std::span<const std::string_view> headers;
    bool preproc;
};

const Rules* rules_for(std::string_view lang) {
    static const Rules c{kCHeaders, true}, brace{kCHeaders, false},
        strict{{}, false};
    if(lang == "c" || lang == "cpp") return &c;
    for(const std::string_view l : {"java",
                                    "javascript",
                                    "typescript",
                                    "tsx",
                                    "c_sharp",
                                    "kotlin",
                                    "php",
                                    "dart",
                                    "scala"})
        if(lang == l) return &brace;
    if(lang == "go" || lang == "rust") return &strict;
    return nullptr;
}

bool model_lang(std::string_view l) { return l == "c" || l == "cpp"; }

bool is_closer(char c) { return c == ')' || c == ']' || c == '}'; }
bool is_opener(char c) { return c == '(' || c == '[' || c == '{'; }
bool ident_char(char c) {
    return std::isalnum(static_cast<unsigned char>(c)) || c == '_';
}

std::string_view ltrim(std::string_view s) {
    return s.substr(std::min(s.find_first_not_of(" \t"), s.size()));
}

std::string_view rtrim(std::string_view s) {
    return s.substr(0, s.find_last_not_of(" \t") + 1);
}

std::string_view first_word(std::string_view h) {
    size_t i = 0;
    while(i < h.size() && ident_char(h[i])) ++i;
    return h.substr(0, i);
}

bool ends_with_word(std::string_view t, std::string_view w) {
    return t.ends_with(w) &&
           (t.size() == w.size() || !ident_char(t[t.size() - w.size() - 1]));
}

bool ends_cont(std::string_view t) {
    if(t.empty()) return false;
    const char c = t.back(), b = t.size() > 1 ? t[t.size() - 2] : 0;
    switch(c) {
        case '+':
        case '-': return b != c;
        case '*': return b != '.';  // `import a.b.*` is a wildcard, not a product
        case '?': return b == ' ';  // `String?` is a type; `cond ?` is a ternary
        case ':': return b == '?';  // elvis `?:` at end of line
        case '=':
        case '/':
        case '%':
        case '.':
        case '|':
        case '^':
        case '&':
        case '\\': return true;
        case '<': return b == '<';
        case '>': return b == '-';
        default: return false;
    }
}

bool starts_cont(std::string_view h) {
    if(h.empty()) return false;
    if(h.starts_with("->") || h.starts_with("<<") || h.starts_with("&&") ||
       h.starts_with("||"))
        return true;
    if(h[0] == '?' || h[0] == ',') return true;
    if(h[0] == '.') return !h.starts_with("...");
    if(h[0] == ':') return !h.starts_with("::");
    return false;
}

bool starts_label(std::string_view h) {
    const std::string_view w = first_word(h);
    if(w == "case") return true;
    if(w != "default" && w != "public" && w != "private" && w != "protected")
        return false;
    const std::string_view rest = ltrim(h.substr(w.size()));
    return rest.starts_with(':') && !rest.starts_with("::");
}

struct Opener {
    size_t line, col;
    char ch;
};

class Scan {
public:
    Scan(Syntax& s, const PieceTable& pt, const Rules& r)
        : _syn(s), _pt(pt), _r(r) {}
    const std::string& text(size_t l) {
        auto [it, fresh] = _raw.try_emplace(l);
        if(fresh) it->second = _pt.line_text(l);
        return it->second;
    }

    const std::string& code(size_t l) {
        auto [it, fresh] = _code.try_emplace(l);
        std::string& s = it->second;
        if(!fresh) return s;
        s = text(l);
        if(_r.preproc && (ltrim(s).starts_with('#') || pp_cont(l))) {
            s.assign(s.size(), ' ');
            return s;
        }
        const size_t base = _pt.line_start(l);
        bool seen = false;
        for(size_t i = 0; i < s.size();) {
            const char c = s[i];
            if(c == ' ' || c == '\t') {
                ++i;
                continue;
            }
            const bool probe = !seen || kProbe.contains(c);
            seen = true;
            const auto lit =
                probe ? _syn.literal_at(base + i) : Syntax::LitSpan{};
            if(lit.kind == Syntax::Lit::None) {
                ++i;
                continue;
            }
            const size_t to =
                std::min(s.size(), lit.end > base ? lit.end - base : i + 1);
            const char fill = lit.kind == Syntax::Lit::Comment ? ' ' : '_';
            for(size_t k = i; k < to; ++k) s[k] = fill;
            i = std::max(to, i + 1);
        }
        return s;
    }

    std::string_view head(size_t l) { return ltrim(code(l)); }
    std::string_view tail(size_t l) { return rtrim(code(l)); }
    bool blank(size_t l) { return head(l).empty(); }

    int ind(size_t l) {
        int c = 0;
        for(const char ch : text(l)) {
            if(ch == ' ') ++c;
            else if(ch == '\t') c += opt_ts() - c % opt_ts();
            else break;
        }
        return c;
    }

    std::optional<size_t> prev_significant(size_t l) {
        while(l-- > 0)
            if(!blank(l)) return l;
        return std::nullopt;
    }

    std::optional<Opener> unclosed_before(size_t line, size_t col) {
        std::string seen;
        bool semi = false;
        size_t end = col;
        for(size_t l = line, n = 0;; --l, ++n) {
            const std::string& s = code(l);
            for(size_t i = std::min(end, s.size()); i-- > 0;) {
                const char c = s[i];
                if(c == ';' && seen.empty()) semi = true;
                else if(is_closer(c)) seen.push_back(c);
                else if(is_opener(c)) {
                    if(!seen.empty()) {
                        seen.pop_back();
                        continue;
                    }
                    if(c != '{' && semi &&
                       !ends_with_word(rtrim(std::string_view(s).substr(0, i)),
                                       "for"))
                        continue;
                    return Opener{l, i, c};
                }
            }
            if(l == 0 || n >= kMaxScan) break;
            end = std::string::npos;
        }
        return std::nullopt;
    }

    size_t anchor_line(size_t l, int depth = 0) {
        if(depth > 24) return l;
        const std::string& s = code(l);
        std::string open;
        std::optional<size_t> unmatched;
        for(size_t i = 0; i < s.size(); ++i) {
            if(is_opener(s[i])) open.push_back(s[i]);
            if(is_closer(s[i])) {
                if(open.empty()) unmatched = i;
                else open.pop_back();
            }
        }
        if(!unmatched) return l;
        const auto o = unclosed_before(l, *unmatched);
        return o ? anchor_line(o->line, depth + 1) : l;
    }

    size_t stmt_start(size_t p) {
        size_t l = anchor_line(p);
        const auto o = unclosed_before(l, 0);
        const size_t lo = o ? o->line + 1 : 0;
        while(l > lo) {
            const auto q = prev_significant(l);
            if(!q || *q < lo) break;
            if(!ends_cont(tail(*q)) && !starts_cont(head(l)) && !in_string(l) &&
               !(tail(*q).ends_with(',') && init_chain(*q)))
                break;
            l = anchor_line(*q);
        }
        return l;
    }

    size_t owner(const Opener& o) {
        const size_t l = anchor_line(o.line);
        const std::string_view h = head(l);
        return (h.starts_with(',') ||
                (h.starts_with(':') && !h.starts_with("::")))
                   ? stmt_start(l)
                   : l;
    }

    // line p ends in a `)` that closes the paren of an if/for/while, as
    // opposed to a call like `if (a) foo(x)` that already finished its body
    bool header_paren_end(size_t p) {
        const std::string& s = code(p);
        const size_t at = s.find_last_not_of(" \t");
        if(at == std::string::npos || s[at] != ')') return false;
        const auto o = unclosed_before(p, at);
        if(!o || o->ch != '(') return false;
        const std::string_view pre =
            rtrim(std::string_view(code(o->line)).substr(0, o->col));
        for(const std::string_view h : _r.headers)
            if(h != "else" && h != "do" && ends_with_word(pre, h)) return true;
        return false;
    }

    bool braceless_header(size_t p) {
        const std::string_view t = tail(p);
        if(t.empty()) return false;
        const std::string_view kw = first_word(head(anchor_line(p)));
        if(std::ranges::find(_r.headers, kw) == _r.headers.end()) return false;
        if(t.back() == ')') return header_paren_end(p);
        return ends_with_word(t, "else") || ends_with_word(t, "do");
    }

    size_t pop_braceless(size_t p, size_t lo, bool once) {
        size_t base = anchor_line(p);
        while(base > lo) {
            const auto q = prev_significant(base);
            if(!q || *q < lo || !braceless_header(*q)) break;
            base = anchor_line(*q);
            if(once) break;
        }
        return base;
    }

    bool is_scope_block(size_t l) {  // namespace
        const std::string_view w = first_word(head(l));
        return w == "namespace" || (w == "extern" && text(l).contains('"'));
    }

    bool indent_ns(const Opener& o, size_t ow) {
        if(opts.indent_namespace != 2) return opts.indent_namespace == 1;
        for(size_t l = o.line + 1; l < _pt.line_count() && l < o.line + 50; ++l)
            if(!blank(l)) return ind(l) > ind(ow) && !is_closer(head(l)[0]);
        return false;
    }

    std::optional<int> pp_cont(size_t l) {  // line continue
        if(!_r.preproc || l == 0 || !rtrim(text(l - 1)).ends_with('\\'))
            return std::nullopt;
        size_t k = l - 1;
        while(k > 0 && rtrim(text(k - 1)).ends_with('\\')) --k;
        if(!ltrim(text(k)).starts_with('#')) return std::nullopt;
        return k == l - 1 ? opt_sw() : ind(l - 1);
    }

    std::optional<size_t> init_chain(size_t q) {  // q ends in ','
        for(size_t n = 0; n < 64; ++n) {
            const std::string_view h = head(q);
            if(h.starts_with(':') && !h.starts_with("::")) return q;
            const auto p = prev_significant(q);
            if(!p || !tail(*p).ends_with(',')) return std::nullopt;
            q = *p;
        }
        return std::nullopt;
    }

    bool in_string(size_t l) {  // line starts inside a string
        const size_t ls = _pt.line_start(l);
        const Syntax::LitSpan lit = _syn.literal_at(ls);
        return lit.kind == Syntax::Lit::String && lit.start < ls;
    }

    // `case`/`default` labels of switch `o`: 0 flat, 1 indent, 2 follow
    // siblings
    bool indent_case(const Opener& o, size_t ow, size_t line) {
        if(opts.indent_case != 2) return opts.indent_case == 1;
        const auto sibling = [&](size_t l) -> std::optional<bool> {
            const std::string_view w = first_word(head(l));
            if(w != "case" && w != "default") return std::nullopt;
            const auto ob =
                unclosed_before(l, 0);  // must belong to THIS switch,
            if(!ob || ob->line != o.line ||
               ob->col != o.col)  // not a nested one
                return std::nullopt;
            return ind(l) > ind(ow);
        };
        for(size_t l = line; l-- > o.line + 1;)  // labels above first
            if(const auto r = sibling(l)) return *r;
        for(size_t l = line + 1; l < _pt.line_count() && l < line + 60; ++l)
            if(const auto r = sibling(l)) return *r;  // then below
        return true;                                  // none yet: indent
    }

    std::optional<int> align_col(const Opener& o) {
        const size_t k = code(o.line).find_first_not_of(" \t", o.col + 1);
        if(k == std::string::npos) return std::nullopt;
        return cx_to_rx(text(o.line), static_cast<int>(k));
    }

private:
    Syntax& _syn;
    const PieceTable& _pt;
    const Rules& _r;
    std::unordered_map<size_t, std::string> _raw, _code;
};

std::optional<int>
structural(Syntax& syn, const PieceTable& pt, size_t line, const Rules& r) {
    Scan sc(syn, pt, r);
    const int sw = opt_sw();
    const std::string_view cur = sc.head(line);
    if(r.preproc && ltrim(sc.text(line)).starts_with('#')) return 0;
    if(const auto pc = sc.pp_cont(line)) return *pc;
    const auto o = sc.unclosed_before(line, 0);
    const auto p = sc.prev_significant(line);
    const size_t lo = o ? o->line + 1 : 0;
    const auto inside = [&]() -> int {
        const auto ow = sc.owner(*o);
        if(o->ch == '{' && sc.is_scope_block(ow) && !sc.indent_ns(*o, ow))
            return sc.ind(ow);
        if(o->ch != '{')
            if(const auto a = sc.align_col(*o)) return *a;
        return sc.ind(ow) + sw;
    };
    const auto fix = [&](size_t base) {
        return (o && base < lo) ? inside() : sc.ind(base);
    };

    if(!cur.empty() && is_closer(cur[0])) {
        if(!o) return std::nullopt;
        return sc.ind(sc.owner(*o));
    }
    if(o && o->ch == '{' && starts_label(cur)) {
        const size_t ow = sc.owner(*o);
        const bool in =
            first_word(sc.head(ow)) == "switch" && sc.indent_case(*o, ow, line);
        return sc.ind(ow) + (in ? sw : 0);
    }
    if(o && p && *p == o->line) return inside();
    if(!p) return 0;
    if(starts_label(sc.head(*p)) && sc.tail(*p).ends_with(':') &&
       !starts_label(cur))
        return sc.ind(*p) + sw;
    const size_t s = sc.stmt_start(*p);
    if(cur.starts_with('{')) return fix(s);
    if(sc.tail(*p).ends_with(',') && (!o || o->ch == '{'))
        if(const auto k = sc.init_chain(*p))
            return sc.ind(*k) + (cur.starts_with(',') ? 0 : 2);
    if(ends_cont(sc.tail(*p)) || starts_cont(cur)) {
        const bool on_cont = *p != s && sc.anchor_line(*p) == *p;
        return on_cont ? sc.ind(*p) : fix(s) + sw;
    }
    if(first_word(cur) == "else") return fix(sc.pop_braceless(s, lo, true));
    if(sc.braceless_header(*p)) return fix(sc.anchor_line(*p)) + sw;
    return fix(sc.pop_braceless(s, lo, false));
}

// ---- html / xml -------------------------------------------------------
// Text-only tag scanner, so a half-typed document indents like a finished
// one. A line sits one level inside the line that opened its innermost
// unclosed element, and a closing tag lines up with its opener's line.
// (`indent_engine=1` still forces the tree-sitter queries, for comparing)
bool markup_lang(std::string_view l) {
    return opts.indent_engine != 1 && (l == "html" || l == "xml");
}

bool starts_ci(std::string_view s, std::string_view p) {
    if(s.size() < p.size()) return false;
    for(size_t i = 0; i < p.size(); ++i)
        if(std::tolower(static_cast<unsigned char>(s[i])) != p[i])
            return false;
    return true;
}

bool tag_ch(char c) {
    return std::isalnum(static_cast<unsigned char>(c)) || c == '-' ||
           c == ':' || c == '_' || c == '.';
}

bool one_of(std::string_view v, std::initializer_list<std::string_view> l) {
    return std::ranges::find(l, v) != l.end();
}

// `top` is open and `in` starts: html ends `top` by itself (<li><li>, <p><div>)
bool implied_end(std::string_view top, std::string_view in) {
    if(top == "p")
        return one_of(in,
                      {"address", "article", "aside",   "blockquote",
                       "details", "div",     "dl",      "fieldset",
                       "figure",  "footer",  "form",    "h1",
                       "h2",      "h3",      "h4",      "h5",
                       "h6",      "header",  "hr",      "main",
                       "nav",     "ol",      "p",       "pre",
                       "section", "table",   "ul"});
    if(top == "li") return in == "li";
    if(top == "dt" || top == "dd") return in == "dt" || in == "dd";
    if(top == "td" || top == "th")
        return one_of(in, {"td", "th", "tr", "tbody", "thead", "tfoot"});
    if(top == "tr") return one_of(in, {"tr", "tbody", "thead", "tfoot"});
    if(top == "thead" || top == "tbody") return one_of(in, {"tbody", "tfoot"});
    if(top == "option") return in == "option" || in == "optgroup";
    if(top == "optgroup") return in == "optgroup";
    return false;
}

class MarkupScan {
public:
    MarkupScan(const PieceTable& pt, bool xml) : _pt(pt), _xml(xml) {}

    // nullopt: leave the line alone (comment, CDATA, <pre>, script body)
    std::optional<int> indent(size_t line) {
        while(_next < line) feed(_next++);
        const std::string cur = _pt.line_text(line);
        const std::string_view head = ltrim(cur);
        switch(_mode) {
            case Mode::Comment:
            case Mode::CData:
            case Mode::Decl: return std::nullopt;
            case Mode::Raw:
                if(_stack.back().name != "textarea" && starts_ci(head, _raw_end))
                    return ind(_stack.back().line);
                return std::nullopt;
            case Mode::Tag:  // inside a start tag that spans lines
                if(_quote) return std::nullopt;
                if(head.starts_with('>') || head.starts_with("/>"))
                    return ind(_tline);
                // under the first attribute if it shares the `<tag` line
                return _attr_col >= 0 ? _attr_col : ind(_tline) + opt_sw();
            case Mode::Text: break;
        }
        for(const Open& o : _stack)
            if(o.verbatim) return std::nullopt;
        if(head.starts_with("</")) {
            size_t e = 2;
            while(e < head.size() && tag_ch(head[e])) ++e;
            const std::string n = norm(head.substr(2, e - 2));
            for(size_t i = _stack.size(); i-- > 0;)
                if(_stack[i].name == n) return ind(_stack[i].line);
        }
        size_t depth = _stack.size();
        if(!_xml && head.size() > 1 && head[0] == '<' &&
           std::isalpha(static_cast<unsigned char>(head[1]))) {
            size_t e = 1;
            while(e < head.size() && tag_ch(head[e])) ++e;
            const std::string n = norm(head.substr(1, e - 1));
            while(depth && implied_end(_stack[depth - 1].name, n)) --depth;
        }
        if(!depth) return 0;
        const Open& top = _stack[depth - 1];
        return ind(top.line) + (top.flat ? 0 : opt_sw());
    }

private:
    enum class Mode : uint8_t { Text, Tag, Comment, CData, Decl, Raw };
    struct Open {
        std::string name;
        size_t line;
        bool flat;      // <html>: children stay flush with it
        bool verbatim;  // <pre>: whitespace is content
    };

    int ind(size_t l) const {
        int c = 0;
        for(const char ch : _pt.line_text(l)) {
            if(ch == ' ') ++c;
            else if(ch == '\t') c += opt_ts() - c % opt_ts();
            else break;
        }
        return c;
    }

    std::string norm(std::string_view n) const {
        std::string s(n);
        if(!_xml)
            for(char& c : s)
                c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        return s;
    }

    void feed(size_t l) {
        const std::string s = _pt.line_text(l);
        size_t i = 0;
        while(i < s.size()) {
            switch(_mode) {
                case Mode::Text: i = text(s, i, l); break;
                case Mode::Tag: i = tag(s, i, l); break;
                case Mode::Comment: i = until(s, i, "-->"); break;
                case Mode::CData: i = until(s, i, "]]>"); break;
                case Mode::Decl: i = decl(s, i); break;
                case Mode::Raw: i = raw(s, i, l); break;
            }
        }
    }

    size_t until(const std::string& s, size_t i, std::string_view end) {
        const size_t e = s.find(end, i);
        if(e == std::string::npos) return s.size();
        _mode = Mode::Text;
        return e + end.size();
    }

    size_t text(const std::string& s, size_t i, size_t l) {
        const size_t lt = s.find('<', i);
        if(lt == std::string::npos) return s.size();
        const std::string_view r = std::string_view(s).substr(lt);
        if(r.starts_with("<!--")) return _mode = Mode::Comment, lt + 4;
        if(r.starts_with("<![CDATA[")) return _mode = Mode::CData, lt + 9;
        if(r.starts_with("<?") || r.starts_with("<!")) {
            _mode = Mode::Decl;
            _pi = r[1] == '?';
            _depth = 0;
            return lt + 2;
        }
        const size_t n = r.starts_with("</") ? 2 : 1;
        if(r.size() <= n || !(std::isalpha(static_cast<unsigned char>(r[n])) ||
                              r[n] == '_' || r[n] == ':'))
            return lt + 1;
        size_t e = n;
        while(e < r.size() && tag_ch(r[e])) ++e;
        _tname = norm(r.substr(n, e - n));
        _closing = n == 2;
        _tline = l;
        _quote = 0;
        _attr_col = -1;
        _mode = Mode::Tag;
        return lt + e;
    }

    size_t decl(const std::string& s, size_t i) {
        if(_pi) return until(s, i, "?>");
        for(; i < s.size(); ++i) {  // <!DOCTYPE x [ <!ELEMENT ...> ]>
            if(s[i] == '[') ++_depth;
            else if(s[i] == ']' && _depth > 0) --_depth;
            else if(s[i] == '>' && _depth == 0) {
                _mode = Mode::Text;
                return i + 1;
            }
        }
        return i;
    }

    size_t tag(const std::string& s, size_t i, size_t l) {
        for(; i < s.size(); ++i) {
            const char c = s[i];
            if(l == _tline && _attr_col < 0 && !_quote && c != ' ' &&
               c != '\t' && c != '>' && c != '/')
                _attr_col = cx_to_rx(s, static_cast<int>(i));
            if(_quote) {
                if(c == _quote) _quote = 0;
            } else if(c == '"' || c == '\'') _quote = c;
            else if(c == '>') {
                const size_t k = i ? s.find_last_not_of(" \t", i - 1) : s.npos;
                end_tag(k != s.npos && s[k] == '/');
                return i + 1;
            }
        }
        return i;
    }

    void end_tag(bool self_closing) {
        _mode = Mode::Text;
        if(_closing) {
            for(size_t i = _stack.size(); i-- > 0;)
                if(_stack[i].name == _tname) {
                    _stack.erase(_stack.begin() + static_cast<long>(i),
                                 _stack.end());
                    return;
                }
            return;
        }
        if(!_xml)
            while(!_stack.empty() && implied_end(_stack.back().name, _tname))
                _stack.pop_back();
        if(self_closing) return;
        if(!_xml && one_of(_tname,
                           {"area", "base", "br", "col", "embed", "hr", "img",
                            "input", "link", "meta", "param", "source",
                            "track", "wbr"}))
            return;
        _stack.push_back(
            {_tname, _tline, !_xml && _tname == "html", !_xml && _tname == "pre"});
        if(!_xml && one_of(_tname, {"script", "style", "textarea"})) {
            _mode = Mode::Raw;
            _raw_end = "</" + _tname;
        }
    }

    size_t raw(const std::string& s, size_t i, size_t l) {
        for(size_t k = i; k + _raw_end.size() <= s.size(); ++k)
            if(starts_ci(std::string_view(s).substr(k), _raw_end)) {
                _tname = _raw_end.substr(2);
                _closing = true;
                _tline = l;
                _quote = 0;
                _attr_col = -1;
                _mode = Mode::Tag;
                return k + _raw_end.size();
            }
        return s.size();
    }

    const PieceTable& _pt;
    bool _xml;
    Mode _mode = Mode::Text;
    std::vector<Open> _stack;
    size_t _next = 0;     // first line not scanned yet
    std::string _tname;   // tag being read
    std::string _raw_end;  // "</script" while in a raw-text element
    bool _closing = false, _pi = false;
    size_t _tline = 0;
    int _attr_col = -1;  // column of the first attribute, if on the `<tag` line
    char _quote = 0;
    int _depth = 0;
};

std::optional<std::string> markup_ws(MarkupScan& ms, size_t line) {
    const auto c = ms.indent(line);
    if(!c) return std::nullopt;
    return indent::ws_for_cols(*c);
}

std::optional<std::string>
markup_ws(const PieceTable& pt, bool xml, size_t line) {
    MarkupScan ms(pt, xml);
    return markup_ws(ms, line);
}

bool is_label_prefix(std::string_view tok) {
    return starts_label(tok) && tok.ends_with(':');
}

}  // namespace

namespace indent {
std::string unit() {
    return opt_et() ? std::string(static_cast<size_t>(opt_sw()), ' ')
                    : std::string("\t");
}

std::string_view leading_ws(std::string_view line) {
    size_t i = 0;
    while(i < line.size() && (line[i] == ' ' || line[i] == '\t')) ++i;
    return line.substr(0, i);
}

std::string ws_for_cols(int cols) {
    if(cols <= 0) return {};
    if(opt_et()) return std::string(static_cast<size_t>(cols), ' ');
    return std::string(static_cast<size_t>(cols / opt_ts()), '\t') +
           std::string(static_cast<size_t>(cols % opt_ts()), ' ');
}

std::string for_newline(std::string_view before) {
    std::string out(leading_ws(before));
    const size_t last = before.find_last_not_of(" \t");
    if(last != std::string_view::npos && is_opener(before[last])) out += unit();
    return out;
}

std::string for_open_above(std::string_view line) {
    return std::string(leading_ws(line));
}

void reindent_lines(
    Model& m, Syntax& syn, PieceTable& pt, bool eol, size_t l0, size_t l1) {
    PieceTable::Group g(pt);
    std::optional<MarkupScan> mk;  // one forward pass for the whole range
    if(markup_lang(syn.lang())) mk.emplace(pt, syn.lang() == "xml");
    for(size_t l = l0; l <= l1; ++l) {
        const std::string line = pt.line_text(l);
        if(line.find_first_not_of(" \t") == std::string::npos) continue;
        const auto ws =
            mk ? markup_ws(*mk, l) : from_tree(m, syn, pt, eol, l);
        if(!ws) continue;
        const std::string_view cur = leading_ws(line);
        if(cur == *ws) continue;
        const size_t at = pt.line_start(l);
        if(!cur.empty()) pt.remove(at, cur.size());
        if(!ws->empty()) pt.insert(at, *ws);
    }
}

PasteAnchor paste_anchor(PieceTable& pt, size_t at) {
    const size_t l = pt.line_of(at);
    const std::string t = pt.line_text(l);
    const size_t col = at - pt.line_start(l);
    const std::string_view head = std::string_view(t).substr(0, col);
    const bool blank = t.find_first_not_of(" \t") == std::string::npos;
    const int lead = cx_to_rx(t, static_cast<int>(leading_ws(t).size()));

    if(head.find_first_not_of(" \t") != std::string_view::npos)
        return {false, lead, 0};
    if(!head.empty()) {
        const int w = cx_to_rx(t, static_cast<int>(col));
        return {true, w, w};
    }
    if(!blank) return {true, lead, 0};
    for(size_t k = l; k-- > 0;) {
        const std::string p = pt.line_text(k);
        const size_t last = p.find_last_not_of(" \t");
        if(last == std::string::npos) continue;
        std::string w(leading_ws(p));
        if(is_opener(p[last]) || p[last] == ':') w += unit();
        return {true, cx_to_rx(w, static_cast<int>(w.size())), 0};
    }
    return {true, 0, 0};
}

void shift_block(Syntax& syn,
                 PieceTable& pt,
                 bool eol,
                 size_t l0,
                 size_t l1,
                 PasteAnchor a) {
    const size_t from = a.first_complete ? l0 : l0 + 1;
    if(from > l1) return;
    const auto blank = [](const std::string& s) {
        return s.find_first_not_of(" \t") == std::string::npos;
    };
    const auto width = [&](size_t l, const std::string& s) {
        return cx_to_rx(s, static_cast<int>(leading_ws(s).size())) -
               (l == l0 ? a.prefix : 0);
    };
    syn.update(pt, eol);
    std::vector<char> skip(l1 - from + 1, 0);
    int base = -1;
    for(size_t l = from; l <= l1; ++l) {
        const std::string s = pt.line_text(l);
        const size_t ls = pt.line_start(l);
        const Syntax::LitSpan lit = syn.literal_at(ls);
        if(lit.kind == Syntax::Lit::String && lit.start < ls) {
            skip[l - from] = 1;
            continue;
        }
        if(blank(s)) continue;
        const int w = width(l, s);
        if(a.first_complete) {
            if(base < 0) base = w;
        } else {
            base = base < 0 ? w : std::min(base, w);
        }
    }
    if(base < 0) return;
    PieceTable::Group g(pt);
    for(size_t l = from; l <= l1; ++l) {
        if(skip[l - from]) continue;
        const std::string s = pt.line_text(l);
        if(blank(s)) continue;
        const std::string ws =
            ws_for_cols(std::max(0, width(l, s) - base + a.target));
        const std::string_view cur = leading_ws(s);
        if(cur == ws) continue;
        const size_t at = pt.line_start(l);
        if(!cur.empty()) pt.remove(at, cur.size());
        if(!ws.empty()) pt.insert(at, ws);
    }
}

std::optional<std::string>
from_tree(Model& m, Syntax& syn, PieceTable& pt, bool eol, size_t line) {
    syn.update(pt, eol);
    if(markup_lang(syn.lang()))
        return markup_ws(pt, syn.lang() == "xml", line);
    const size_t ls = pt.line_start(line);
    const Syntax::LitSpan lit = syn.literal_at(ls);
    if(lit.kind != Syntax::Lit::None && lit.start < ls) {
        if(lit.kind == Syntax::Lit::String) return std::nullopt;
        const std::string t = pt.line_text(line);
        const size_t f = t.find_first_not_of(" \t");
        if(f == std::string::npos || t[f] != '*') return std::nullopt;
        const size_t ol = pt.line_of(lit.start);
        return ws_for_cols(
            cx_to_rx(pt.line_text(ol), int(lit.start - pt.line_start(ol))) + 1);
    }
    syn.update(pt, eol);
    const auto lang = syn.lang();
    const Rules* r = rules_for(lang);
    std::optional<int> st;
    if(model_lang(lang)) st = m.indent_for(syn, pt, line);
    else if(r) st = structural(syn, pt, line, *r);
    const std::optional<int> ts = syn.indent_for(line);
    const std::optional<int> cols = opts.indent_engine == 1   ? ts
                                    : opts.indent_engine == 2 ? st
                                                              : (st ? st : ts);
    if(std::getenv("WINTER_INDENT_LOG")) {
        const int legacy = (model_lang(lang) && r)
                               ? structural(syn, pt, line, *r).value_or(-1)
                               : st.value_or(-1);
        std::ofstream("/tmp/winter-indent.log", std::ios::app) << std::format(
            "line={} lang={} ie={} model={} legacy={} ts={} applied={} | {}\n",
            line + 1,
            lang,
            opts.indent_engine,
            st.value_or(-1),
            legacy,
            ts.value_or(-1),
            cols.value_or(-1),
            pt.line_text(line));
    }
    if(!cols) return std::nullopt;
    return ws_for_cols(*cols);
}

bool is_label(std::string_view tok) { return is_label_prefix(tok); }

}  // namespace indent
