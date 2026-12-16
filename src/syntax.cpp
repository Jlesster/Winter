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

#include "syntax.hpp"
#include <tree_sitter/api.h>
#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <format>
#include <optional>
#include <regex>
#include <sstream>
#include <string_view>
#include <system_error>
#include <thread>
#include <tuple>
#include <unordered_map>
#include <vector>
#include "filetype.hpp"
#include "loop.hpp"
#include "options.hpp"
#include "parser.hpp"
#include "piece.hpp"
#include "theme.hpp"
#include "virt.hpp"

#define X(n) extern "C" const TSLanguage* tree_sitter_##n();
WINTER_TS_LANGS(X)
#undef X

namespace {
struct LangEntry {
    std::string_view name;
    const TSLanguage* (*fn)();
};
const LangEntry kLangs[] = {
#define X(n) {#n, tree_sitter_##n},
    WINTER_TS_LANGS(X)
#undef X
};

struct ReadCtx {
    const PieceTable* pt;
    bool nl;
};

struct QueryEntry {
    std::string_view name, src;
};
const QueryEntry kQueries[] = {
#include "ts_queries.inc"
};
const QueryEntry kIndents[] = {
#include "ts_indents.inc"
};
constexpr std::pair<std::string_view, std::string_view> kInherits[] = {
    {"cpp", "c"}
};

std::string_view query_src(std::string_view n) {
    for(const auto& q : kQueries)
        if(q.name == n) return q.src;
    return {};
}

std::string query_text(std::string_view n,
                       std::string_view kind = "highlights") {
    if(auto s = parser_query(n, kind); !s.empty()) return s;
    return kind == "highlights" ? std::string(query_src(n)) : std::string{};
}

std::string indent_text(std::string_view n) {
    if(auto s = parser_query(n, "indents"); !s.empty()) return s;
    for(const auto& q : kIndents)
        if(q.name == n) return std::string(q.src);
    return {};
}

constexpr uint32_t MAUVE = 0xcba6f7, GREEN = 0xa6e3a1, PEACH = 0xfab387,
                   BLUE = 0x89b4fa, YELLOW = 0xf9e2af, RED = 0xf38ba8,
                   MAROON = 0xeba0ac, LAV = 0xb4befe, SKY = 0x89dceb,
                   SAPPH = 0x74c7ec, PINK = 0xf5c2e7, OV0 = 0x6c7086,
                   OV2 = 0x9399b2;

const std::unordered_map<std::string_view, Style> kTheme = {
    {"keyword",              {.fg = MAUVE}                         },
    {"conditional",          {.fg = MAUVE}                         },
    {"repeat",               {.fg = MAUVE}                         },
    {"include",              {.fg = MAUVE}                         },
    {"exception",            {.fg = MAUVE}                         },
    {"storageclass",         {.fg = MAUVE}                         },
    {"preproc",              {.fg = PINK}                          },
    {"define",               {.fg = PINK}                          },
    {"string",               {.fg = GREEN}                         },
    {"character",            {.fg = GREEN}                         },
    {"string.escape",        {.fg = PINK}                          },
    {"escape",               {.fg = PINK}                          },
    {"number",               {.fg = PEACH}                         },
    {"float",                {.fg = PEACH}                         },
    {"boolean",              {.fg = PEACH}                         },
    {"constant",             {.fg = PEACH}                         },
    {"function",             {.fg = BLUE}                          },
    {"method",               {.fg = BLUE}                          },
    {"function.builtin",     {.fg = RED}                           },
    {"constructor",          {.fg = SAPPH}                         },
    {"type",                 {.fg = YELLOW}                        },
    {"attribute",            {.fg = YELLOW}                        },
    {"namespace",            {.fg = LAV}                           },
    {"module",               {.fg = LAV}                           },
    {"property",             {.fg = LAV}                           },
    {"field",                {.fg = LAV}                           },
    {"variable.parameter",   {.fg = MAROON}                        },
    {"parameter",            {.fg = MAROON}                        },
    {"variable.builtin",     {.fg = RED}                           },
    {"label",                {.fg = SAPPH}                         },
    {"operator",             {.fg = SKY}                           },
    {"punctuation",          {.fg = OV2}                           },
    {"comment",              {.fg = OV0, .attrs = ATTR_ITALIC}     },
    {"variable.member",      {.fg = LAV}                           },
    {"keyword.directive",    {.fg = PINK}                          }, // C/C++ #include, #define
    {"function.macro",       {.fg = MAUVE}                         },
    {"string.regexp",        {.fg = PEACH}                         },
    {"string.special",       {.fg = SAPPH}                         },
    {"string.special.url",   {.fg = SAPPH, .attrs = ATTR_UNDERLINE}},
    {"character.special",    {.fg = PINK}                          },
    {"comment.error",        {.fg = RED, .attrs = ATTR_BOLD}       },
    {"comment.warning",      {.fg = YELLOW, .attrs = ATTR_BOLD}    },
    {"comment.todo",         {.fg = BLUE, .attrs = ATTR_BOLD}      },
    {"comment.note",         {.fg = BLUE, .attrs = ATTR_BOLD}      },
    {"tag",                  {.fg = MAUVE}                         },
    {"tag.attribute",        {.fg = YELLOW}                        },
    {"tag.delimiter",        {.fg = SKY}                           },
    {"markup.heading",       {.fg = BLUE, .attrs = ATTR_BOLD}      },
    {"markup.strong",        {.attrs = ATTR_BOLD}                  },
    {"markup.italic",        {.attrs = ATTR_ITALIC}                },
    {"markup.strikethrough", {.attrs = ATTR_STRIKE}                },
    {"markup.link",          {.fg = LAV, .attrs = ATTR_UNDERLINE}  },
    {"markup.link.url",      {.fg = SAPPH, .attrs = ATTR_UNDERLINE}},
    {"markup.raw",           {.fg = GREEN}                         },
    {"markup.list",          {.fg = MAUVE}                         },
    {"markup.quote",         {.fg = OV2, .attrs = ATTR_ITALIC}     },
    {"diff.plus",            {.fg = GREEN}                         },
    {"diff.minus",           {.fg = RED}                           },
    {"diff.delta",           {.fg = YELLOW}                        },
};

std::optional<Style> theme_for(std::string_view cap,
                               std::string_view lang = {}) {
    if(!lang.empty())
        if(const auto u =
               theme_override(std::string(cap) + "." + std::string(lang)))
            return u;
    while(!cap.empty()) {
        if(const auto u = theme_override(cap)) return u;
        if(const auto it = kTheme.find(cap); it != kTheme.end())
            return it->second;
        const auto dot = cap.rfind('.');
        if(dot == std::string_view::npos) break;
        cap = cap.substr(0, dot);
    }
    return std::nullopt;
}

// A highlight pattern whose captures all resolve to no style is a no-op in
// compute_spans (`if(!st) continue`), but ts_query_new still analyses it, and
// that analysis is most of the cost of opening a file. Drop such patterns
// before compiling. The theme (overrides included) is read now, so a capture
// that only gains a style later shows up the next time the language is
// compiled. WINTER_TS_NOPRUNE=1 compiles the full query, for comparison.
std::string prune_query(std::string_view src, std::string_view lang) {
    if(src.empty() || std::getenv("WINTER_TS_NOPRUNE")) return std::string(src);
    std::unordered_map<std::string, bool> styled;
    const auto has_style = [&](std::string_view cap) {
        auto it = styled.find(std::string(cap));
        if(it == styled.end())
            it =
                styled
                    .emplace(std::string(cap), theme_for(cap, lang).has_value())
                    .first;
        return it->second;
    };
    const size_t n = src.size();
    size_t i = 0;
    const auto skip_ws = [&] {
        for(;;) {
            while(i < n && std::isspace(static_cast<unsigned char>(src[i])))
                ++i;
            if(i < n && src[i] == ';') {
                while(i < n && src[i] != '\n') ++i;
                continue;
            }
            return;
        }
    };
    const auto skip_string = [&] {  // at the opening quote
        for(++i; i < n && src[i] != '"'; ++i)
            if(src[i] == '\\') ++i;
        if(i < n) ++i;
    };
    const auto is_delim = [](char c) {
        return std::isspace(static_cast<unsigned char>(c)) ||
               std::string_view("()[]\";@").contains(c);
    };
    const auto read_cap = [&] {  // at '@'
        const size_t a = ++i;
        while(i < n && !is_delim(src[i])) ++i;
        return src.substr(a, i - a);
    };

    std::string out;
    out.reserve(src.size());
    for(;;) {
        skip_ws();
        if(i >= n) break;
        const size_t start = i;
        bool keep = false, any_cap = false;
        const auto note = [&](std::string_view cap) {
            any_cap = true;
            if(!keep && has_style(cap)) keep = true;
        };
        // One top-level form: a balanced (...) or [...], a string, or a bare
        // token. Anything malformed is kept for ts_query_new to report.
        if(src[i] == '(' || src[i] == '[') {
            int depth = 0;
            while(i < n) {
                const char c = src[i];
                if(c == '"') {
                    skip_string();
                    continue;
                }
                if(c == ';') {
                    while(i < n && src[i] != '\n') ++i;
                    continue;
                }
                if(c == '@') {
                    note(read_cap());
                    continue;
                }
                ++i;
                if(c == '(' || c == '[') ++depth;
                else if((c == ')' || c == ']') && --depth == 0) break;
            }
        } else if(src[i] == '"') {
            skip_string();
        } else {
            while(i < n && !is_delim(src[i])) ++i;
            if(i == start) ++i;
            keep = true;
        }
        // Trailing quantifiers and captures belong to the same pattern.
        size_t end = i;
        for(;;) {
            skip_ws();
            if(i < n && std::string_view("?*+").contains(src[i])) {
                end = ++i;
            } else if(i < n && src[i] == '@') {
                note(read_cap());
                end = i;
            } else break;
        }
        i = end;
        if(keep || !any_cap) {
            out.append(src.substr(start, end - start));
            out += '\n';
        }
    }
    return out;
}

// Per-pattern `(#set! priority N)`, default 100 like neovim. Captures are
// layered by (priority, tree-sitter's capture order), not by pattern index:
// a capture that starts at the same byte as, and encloses, another one is
// handed out first, so the inner one wins (`&` inside a reference parameter).
std::vector<int> pattern_priorities(TSQuery* q) {
    const uint32_t pc = ts_query_pattern_count(q);
    std::vector<int> out(pc, 100);
    for(uint32_t p = 0; p < pc; ++p) {
        uint32_t n;
        const TSQueryPredicateStep* s =
            ts_query_predicates_for_pattern(q, p, &n);
        std::vector<std::string> cur;
        bool ok = true;
        for(uint32_t i = 0; i < n; ++i) {
            if(s[i].type == TSQueryPredicateStepTypeDone) {
                if(ok && cur.size() >= 3 && cur[0] == "set!" &&
                   cur[1] == "priority")
                    out[p] = std::atoi(cur[2].c_str());
                cur.clear();
                ok = true;
            } else if(s[i].type == TSQueryPredicateStepTypeString) {
                uint32_t l;
                const char* v =
                    ts_query_string_value_for_id(q, s[i].value_id, &l);
                cur.emplace_back(v, l);
            } else ok = false;  // not a plain set
        }
    }
    return out;
}

constexpr uint32_t kRainbow[] = {RED, PEACH, YELLOW, GREEN, SKY, BLUE, MAUVE};

bool is_generic(std::string_view t) {
    return t == "template_argument_list" || t == "template_parameter_list" ||
           t == "type_arguments" || t == "type_parameters";
}

// html-like grammars: an element's tags sit at its own depth, whatever is
// inside it one deeper (<html> 0, <head>/<body> 1, <main> 2, ...).
// tree-sitter-xml uses the same `element` name; its children are
// STag / content / ETag, so `content` lands one deeper like any other
// non-tag child.
bool is_html_elem(std::string_view t) {
    return t == "element" || t == "script_element" || t == "style_element";
}

bool is_html_tag(std::string_view t) {
    return t == "start_tag" || t == "end_tag" || t == "self_closing_tag" ||
           t == "STag" || t == "ETag" || t == "EmptyElemTag";
}

void paint(std::vector<Span>& v, size_t x, uint32_t fg) {
    auto it = std::ranges::upper_bound(v, x, {}, &Span::start);
    if(it != v.begin() && std::prev(it)->end > x) {
        const Span p = *std::prev(it);
        it = v.erase(std::prev(it));
        Style st = p.st;
        st.fg = fg;
        if(p.start < x) it = std::next(v.insert(it, Span{p.start, x, p.st}));
        it = std::next(v.insert(it, Span{x, x + 1, st}));
        if(x + 1 < p.end) v.insert(it, Span{x + 1, p.end, p.st});
        return;
    }
    v.insert(it, Span{x, x + 1, Style{.fg = fg}});
}

std::string lua_to_ecma(std::string_view p) {
    std::string o;
    bool in_set = false;
    for(size_t i = 0; i < p.size(); ++i) {
        const char c = p[i];
        if(c == '%' && i + 1 < p.size()) {
            switch(const char k = p[++i]) {
                case 'a': o += in_set ? "A-Za-z" : "[A-Za-z]"; break;
                case 'l': o += in_set ? "a-z" : "[a-z]"; break;
                case 'u': o += in_set ? "A-Z" : "[A-Z]"; break;
                case 'w': o += in_set ? "A-Za-z0-9" : "[A-Za-z0-9]"; break;
                case 'd': o += "\\d"; break;
                case 's': o += "\\s"; break;
                default: o += '\\'; o += k;
            }
            continue;
        }
        if(c == '[') in_set = true;
        else if(c == ']') in_set = false;
        // literal in Lua patterns, syntax in ECMAScript ("%${" must not throw)
        else if(!in_set && (c == '{' || c == '}' || c == '|')) o += '\\';
        o += c;
    }
    return o;
}

// Lua gsub replacement ("%2", "%%") -> std::regex_replace format ("$2", "%").
std::string lua_repl_to_ecma(std::string_view r) {
    std::string o;
    for(size_t i = 0; i < r.size(); ++i) {
        if(r[i] == '%' && i + 1 < r.size()) {
            const char k = r[++i];
            if(k >= '0' && k <= '9') {
                o += '$';
                o += k == '0' ? '&' : k;
            } else o += k;
        } else if(r[i] == '$') o += "$$";
        else o += r[i];
    }
    return o;
}

// (#gsub! @injection.language "pat" "repl") on the language name.
std::string apply_gsubs(std::string s, const std::vector<std::pair<std::string, std::string>>& meta) {
    for(const auto& [k, v] : meta) {
        if(k != "gsub") continue;
        const size_t sep = v.find('\x1f');
        if(sep == std::string::npos) continue;
        try {
            s = std::regex_replace(
                s,
                std::regex(lua_to_ecma(v.substr(0, sep))),
                lua_repl_to_ecma(std::string_view(v).substr(sep + 1)));
        } catch(const std::regex_error&) {
        }
    }
    return s;
}

// (B) helpers
using MetaV = std::vector<std::pair<std::string, std::string>>;
std::string meta_get(const MetaV& m, std::string_view k) {
    for(const auto& [a, b] : m)
        if(a == k) return b;
    return {};
}
bool meta_has(const MetaV& m, std::string_view k) {
    return std::ranges::any_of(m,
                               [&](const auto& kv) { return kv.first == k; });
}
std::string_view capture_name(const TSQuery* q, uint32_t id) {
    uint32_t n;
    const char* c = ts_query_capture_name_for_id(q, id, &n);
    return {c, n};
}
const TSLanguage* lang_by_name(std::string_view lang) {
    for(const auto& l : kLangs)
        if(l.name == lang) return l.fn();
    return parser_load(lang);
}
std::string normalize_lang(std::string s) {
    return ft::normalize(std::move(s));
}

const char* ts_read(void* payload, uint32_t byte, TSPoint, uint32_t* n) {
    auto* c = static_cast<ReadCtx*>(payload);
    const auto chunk = c->pt->chunk_at(byte);
    if(!chunk.empty()) {
        *n = static_cast<uint32_t>(chunk.size());
        return chunk.data();
    }
    static constexpr char nl = '\n';
    if(c->nl && byte == c->pt->size()) {
        *n = 1;
        return &nl;
    }
    *n = 0;
    return "";
}

}  // namespace

Syntax::Syntax() : _qc(ts_query_cursor_new()), _parser(ts_parser_new()) {}

Syntax::~Syntax() {
    free_layers();
    ts_query_cursor_delete(_qc);
    if(_tree) ts_tree_delete(_tree);
    ts_parser_delete(_parser);
}

std::string_view Syntax::detect(std::string_view path,
                                std::string_view first_line) {
    return ft::detect(path, first_line);
}

void Syntax::detach() {
    drop_tree();
    free_layers();
    _c = nullptr;
    _adopted = false;
    _waiting.clear();
    _cap_style.clear();
    _span_cache.clear();
    _name = {};
    _seen_rev = ~0ULL;
}

bool Syntax::attach(std::string_view filename, std::string_view first_line) {
    detach();
    const std::string_view lang = detect(filename, first_line);
    if(lang.empty()) return false;
    return use_lang(lang);
}

bool Syntax::attach_lang(std::string_view lang) {
    detach();
    _name_store = normalize_lang(std::string(lang));
    if(_name_store.empty()) return false;
    return use_lang(_name_store);
}

const TSLanguage* Syntax::language_by_name(std::string_view name) {
    for(const auto& l : kLangs)
        if(l.name == name) return l.fn();
    return parser_load(name);
}

bool Syntax::use_lang(std::string_view lang) {
    const TSLanguage* tl = language_by_name(lang);
    if(!tl) return false;
    if(!ts_parser_set_language(_parser, tl)) {
        _err = std::format("{}: grammar ABI not supported by this tree-sitter",
                           lang);
        return false;
    }
    drop_tree();
    _name = lang;
    _c = compile(tl, lang);
    _err.clear();
    if(_sync) wait(_c);
    adopt();
    return true;
}

bool Syntax::adopt() {
    if(_adopted || !ready(_c)) return false;
    _adopted = true;
    _err = _c->err;
    _cap_style.assign(_c->q ? ts_query_capture_count(_c->q) : 0, std::nullopt);
    restyle();
    return true;
}

bool Syntax::poll() {
    bool changed = adopt();
    if(std::ranges::any_of(_waiting,
                           [](const Compiled* c) { return ready(c); }))
        changed = true;
    if(changed && _tree && _pt) recollect();
    return changed;
}

void Syntax::recollect() {
    _waiting.clear();
    free_layers();
    if(LangHl* hl = hl_for(_name))
        collect(ts_tree_root_node(_tree), *hl, 1, _layers);
    _span_cache.clear();
}

void Syntax::parse(const PieceTable& pt, bool trailing_nl) {
    _pt = &pt;
    if(_name.empty()) return;
    ReadCtx ctx{&pt, trailing_nl};
    const TSInput in{.payload = &ctx,
                     .read = ts_read,
                     .encoding = TSInputEncodingUTF8,
                     .decode = nullptr};
    TSTree* t = ts_parser_parse(_parser, _tree, in);
    if(_tree && t) {
        uint32_t n = 0;
        TSRange* r = ts_tree_get_changed_ranges(_tree, t, &n);
        for(uint32_t i = 0; i < n; ++i)
            cache_erase_range(r[i].start_byte, r[i].end_byte);
        std::free(r);
    } else {
        _span_cache.clear();
    }
    drop_tree();
    _tree = t;
    ++_gen;
    _nl = trailing_nl;
    _seen_rev = pt.revision();
    _waiting.clear();
    free_layers();
    if(_tree)
        if(LangHl* hl = hl_for(_name))
            collect(ts_tree_root_node(_tree), *hl, 1, _layers);
    _span_cache.clear();
}

void Syntax::restyle() {
    if(_adopted && _c->q)
        for(uint32_t i = 0; i < _cap_style.size(); ++i) {
            uint32_t n;
            const char* c = ts_query_capture_name_for_id(_c->q, i, &n);
            _cap_style[i] = theme_for({c, n}, _name);
        }
    _span_cache.clear();
}

void Syntax::free_layers() {
    for(Layer& L : _layers) {
        if(L.tree) ts_tree_delete(L.tree);
        if(L.parser) ts_parser_delete(L.parser);
    }
    _layers.clear();
}

Syntax::LangHl* Syntax::hl_for(std::string_view lang) {
    static std::map<std::string, LangHl, std::less<>> g_hl;
    auto it = g_hl.find(lang);
    if(it == g_hl.end()) {
        LangHl h;
        if(const TSLanguage* tl = lang_by_name(lang))
            h.c = compile(tl, lang);  // a cache hit for the document's language
        it = g_hl.emplace(std::string(lang), std::move(h)).first;
    }
    LangHl& h = it->second;
    if(!h.c) return nullptr;
    if(_sync) wait(h.c);
    if(!ready(h.c)) {  // poll() re-collects once it lands
        if(std::ranges::find(_waiting, h.c) == _waiting.end())
            _waiting.push_back(h.c);
        return nullptr;
    }
    if(!h.c->q) return nullptr;
    if(h.rev != theme_rev()) {
        h.cap_style.assign(ts_query_capture_count(h.c->q), std::nullopt);
        for(uint32_t i = 0; i < h.cap_style.size(); ++i) {
            uint32_t n;
            const char* c = ts_query_capture_name_for_id(h.c->q, i, &n);
            h.cap_style[i] = theme_for({c, n}, lang);
        }
        h.rev = theme_rev();
    }
    return &h;
}

void Syntax::collect(TSNode root,
                     LangHl& hl,
                     size_t depth,
                     std::vector<Layer>& out) {
    if(!hl.c->inj || depth > 3) return;
    TSQueryCursor* qc = ts_query_cursor_new();
    ts_query_cursor_exec(qc, hl.c->inj, root);
    std::map<std::pair<std::string, uint32_t>, std::vector<TSRange>> combined;
    TSQueryMatch m;
    while(ts_query_cursor_next_match(qc, &m)) {
        if(!eval(hl.c->inj_preds, m)) continue;
        const Meta& meta = hl.c->inj_meta[m.pattern_index];
        std::string lang = meta_get(meta, "injection.language");
        std::optional<TSNode> content;
        for(uint16_t i = 0; i < m.capture_count; ++i) {
            const auto cn = capture_name(hl.c->inj, m.captures[i].index);
            if(cn == "injection.content") content = m.captures[i].node;
            else if(cn == "injection.language") {
                const uint32_t a = ts_node_start_byte(m.captures[i].node);
                lang = _pt->text(a, ts_node_end_byte(m.captures[i].node) - a);
                lang = apply_gsubs(std::move(lang), meta);
            }
        }
        if(meta_has(meta, "injection.self")) lang = std::string(_name);
        if(!content || lang.empty()) continue;
        lang = normalize_lang(std::move(lang));
        TSRange r{ts_node_start_point(*content),
                  ts_node_end_point(*content),
                  ts_node_start_byte(*content),
                  ts_node_end_byte(*content)};
        // (#offset! @injection.content 0 2 0 -1): trim the range. Only
        // same-row column offsets are supported (they are byte offsets, so
        // the byte positions move with them); row offsets are ignored.
        for(const auto& [k, v] : meta) {
            if(k != "offset") continue;
            std::istringstream is(v);
            std::string cap;
            int r1, c1, r2, c2;
            if(!(is >> cap >> r1 >> c1 >> r2 >> c2) ||
               cap != "injection.content" || r1 != 0 || r2 != 0)
                continue;
            const int64_t sb = int64_t(r.start_byte) + c1,
                          eb = int64_t(r.end_byte) + c2;
            if(sb < 0 || eb <= sb) continue;
            r.start_byte = uint32_t(sb);
            r.end_byte = uint32_t(eb);
            r.start_point.column = uint32_t(int64_t(r.start_point.column) + c1);
            r.end_point.column = uint32_t(int64_t(r.end_point.column) + c2);
        }
        if(meta_has(meta, "injection.combined"))
            combined[{lang, m.pattern_index}].push_back(r);
        else add_layer(lang, {r}, depth, out);
    }
    for(auto& [k, rs] : combined) add_layer(k.first, std::move(rs), depth, out);
    ts_query_cursor_delete(qc);
}

void Syntax::add_layer(const std::string& lang,
                       std::vector<TSRange> rs,
                       size_t depth,
                       std::vector<Layer>& out) {
    LangHl* hl = hl_for(lang);
    const TSLanguage* tl = lang_by_name(lang);
    if(!hl || !tl || rs.empty()) return;
    std::ranges::sort(rs, {}, &TSRange::start_byte);
    TSParser* p = ts_parser_new();
    if(!ts_parser_set_language(p, tl) ||
       !ts_parser_set_included_ranges(
           p, rs.data(), static_cast<uint32_t>(rs.size()))) {
        ts_parser_delete(p);
        return;
    }
    ReadCtx ctx{_pt, _nl};
    const TSInput in{.payload = &ctx,
                     .read = ts_read,
                     .encoding = TSInputEncodingUTF8,
                     .decode = nullptr};
    TSTree* t = ts_parser_parse(p, nullptr, in);
    if(!t) {
        ts_parser_delete(p);
        return;
    }
    out.push_back({lang, std::move(rs), p, t, hl});
    collect(ts_tree_root_node(t), *hl, depth + 1, out);
}

const Syntax::Compiled* Syntax::compile(const TSLanguage* lang,
                                        std::string_view name) {
    // Query text is assembled and pruned here (pruning reads the theme, which
    // belongs to the main thread); only ts_query_new and the predicate tables
    // run on the worker.
    const std::string own_raw = query_text(name);
    std::string full;
    for(const auto& [from, base] : kInherits)
        if(from == name && !own_raw.contains("; inherits:"))
            full = query_text(base) + "\n";
    const bool inherited = !full.empty();
    full = prune_query(full + own_raw, name);
    std::string own = inherited ? prune_query(own_raw, name) : full;
    const std::string own_i = indent_text(name);
    std::string isrc;
    for(const auto& [from, base] : kInherits)
        if(from == name && !own_i.contains("; inherits:"))
            isrc = indent_text(base) + "\n";
    isrc += own_i;
    std::string inj = query_text(name, "injections");

    // Leaked on purpose: a worker may still be filling an entry at exit.
    static auto& cache = *new std::map<
        std::tuple<const TSLanguage*, std::string, std::string, std::string>,
        Compiled>;
    const auto [it, fresh] = cache.try_emplace({lang, full, isrc, inj});
    Compiled& c = it->second;
    if(!fresh) return &c;
    c.lang = lang;
    c.isrc = std::move(isrc);

    const auto job = [&c,
                      full = std::move(full),
                      own = std::move(own),
                      inj = std::move(inj)] {
        build(c, full, own, inj);
        c.ready.store(true, std::memory_order_release);
        c.done_p.set_value();
        loop_wake();  // async-signal-safe write to the wake pipe: redraw
    };
    try {
        std::thread(job).detach();
    } catch(const std::system_error&) {
        job();  // no thread available: compile inline, as before
    }
    return &c;
}

// Runs on the worker. Touches only `c` and tree-sitter's read-only language.
void Syntax::build(Compiled& c,
                   const std::string& full,
                   const std::string& own,
                   const std::string& inj) {
    uint32_t off = 0;
    TSQueryError et{};
    const auto mk = [&](const std::string& src) {
        return ts_query_new(
            c.lang, src.data(), static_cast<uint32_t>(src.size()), &off, &et);
    };
    c.q = mk(full);
    if(!c.q && full != own) c.q = mk(own);
    if(c.q) {
        build_preds(c.q, c.preds, nullptr);
        c.prio = pattern_priorities(c.q);
    } else {
        c.err =
            std::format("query error {} at byte {}", static_cast<int>(et), off);
    }
    if(c.isrc.empty() && c.err.empty())
        c.err = "no indents query, using heuristic";
    if(!inj.empty()) {
        c.inj = mk(inj);
        if(c.inj) build_preds(c.inj, c.inj_preds, &c.inj_meta);
    }
}

// Main thread, first indent_for() on this language.
void Syntax::ensure_indents(const Compiled& c) {
    if(c.iq_tried) return;
    c.iq_tried = true;
    if(c.isrc.empty()) return;
    uint32_t off = 0;
    TSQueryError et{};
    c.iq = ts_query_new(
        c.lang, c.isrc.data(), static_cast<uint32_t>(c.isrc.size()), &off, &et);
    if(c.iq) build_preds(c.iq, c.ipreds, &c.imeta);
}

void Syntax::build_preds(TSQuery* q,
                         std::vector<std::vector<Pred>>& out,
                         std::vector<Meta>* meta) {
    const uint32_t pc = ts_query_pattern_count(q);
    out.assign(pc, {});
    if(meta) meta->assign(pc, {});
    for(uint32_t p = 0; p < pc; ++p) {
        uint32_t n;
        const TSQueryPredicateStep* s =
            ts_query_predicates_for_pattern(q, p, &n);
        std::vector<const TSQueryPredicateStep*> cur;
        for(uint32_t i = 0; i < n; ++i) {
            if(s[i].type == TSQueryPredicateStepTypeDone) {
                add_pred(q, out, meta ? &(*meta)[p] : nullptr, p, cur);
                cur.clear();
            } else cur.push_back(&s[i]);
        }
    }
}

void Syntax::add_pred(TSQuery* q,
                      std::vector<std::vector<Pred>>& out,
                      Meta* meta,
                      uint32_t pattern,
                      const std::vector<const TSQueryPredicateStep*>& s) {
    auto str = [&](const TSQueryPredicateStep* st) {
        uint32_t n;
        const char* c = ts_query_string_value_for_id(q, st->value_id, &n);
        return std::string(c, n);
    };
    if(meta && s.size() >= 2 && s[0]->type == TSQueryPredicateStepTypeString &&
       str(s[0]) == "set!" && s[1]->type == TSQueryPredicateStepTypeString) {
        meta->emplace_back(str(s[1]),
                           s.size() > 2 &&
                                   s[2]->type == TSQueryPredicateStepTypeString
                               ? str(s[2])
                               : std::string("1"));
        return;
    }
    // (#offset! @cap r1 c1 r2 c2) and (#gsub! @cap "pat" "repl"): injection
    // metadata that names a capture. Kept as "offset"/"gsub" entries, tagged
    // with the capture's name so collect() applies them to the right node.
    if(meta && s.size() >= 2 && s[0]->type == TSQueryPredicateStepTypeString &&
       s[1]->type == TSQueryPredicateStepTypeCapture) {
        const std::string pn = str(s[0]);
        uint32_t cl;
        const char* cn = ts_query_capture_name_for_id(q, s[1]->value_id, &cl);
        const std::string cap(cn, cl);
        if(pn == "offset!" && s.size() == 6) {
            meta->emplace_back("offset",
                               cap + " " + str(s[2]) + " " + str(s[3]) + " " +
                                   str(s[4]) + " " + str(s[5]));
            return;
        }
        if(pn == "gsub!" && s.size() == 4 && cap == "injection.language") {
            meta->emplace_back("gsub", str(s[2]) + '\x1f' + str(s[3]));
            return;
        }
    }
    if(s.size() < 2 || s[0]->type != TSQueryPredicateStepTypeString ||
       s[1]->type != TSQueryPredicateStepTypeCapture)
        return;
    std::string name = str(s[0]);
    Pred p;
    p.cap = s[1]->value_id;
    if(name.starts_with("not-")) {
        p.negate = true;
        name.erase(0, 4);
    }
    if(name == "eq?" && s.size() == 3) {
        p.op = Pred::Eq;
        if(s[2]->type == TSQueryPredicateStepTypeCapture) {
            p.rhs_is_cap = true;
            p.rhs_cap = s[2]->value_id;
        } else p.rhs = str(s[2]);
    } else if((name == "match?" || name == "lua-match?" ||
               name == "vim-match?") &&
              s.size() == 3) {
        p.op = Pred::Match;
        p.pat = str(s[2]);
        if(name == "lua-match?") p.pat = lua_to_ecma(p.pat);
    } else if(name == "any-of?") {
        p.op = Pred::AnyOf;
        for(size_t i = 2; i < s.size(); ++i) p.any.push_back(str(s[i]));
    } else if(name == "contains?" || name == "any-contains?") {
        p.op = Pred::Contains;
        for(size_t i = 2; i < s.size(); ++i) p.any.push_back(str(s[i]));
    } else if(name == "kind-eq?" || name == "has-parent?" ||
              name == "has-ancestor?") {
        p.op = name == "kind-eq?"      ? Pred::KindEq
               : name == "has-parent?" ? Pred::HasParent
                                       : Pred::HasAncestor;
        for(size_t i = 2; i < s.size(); ++i) p.any.push_back(str(s[i]));
    } else {
        return;
    }
    out[pattern].push_back(std::move(p));
}

bool Syntax::eval(const std::vector<std::vector<Pred>>& preds,
                  const TSQueryMatch& m) const {
    auto node_of = [&](uint32_t cap) -> std::optional<TSNode> {
        for(uint16_t i = 0; i < m.capture_count; ++i)
            if(m.captures[i].index == cap) return m.captures[i].node;
        return std::nullopt;
    };
    // Text of a capture as a view. Points into the piece table when the node
    // sits in one chunk (the usual case: no allocation), else into `scratch`.
    auto text_of =
        [&](uint32_t cap,
            std::string& scratch) -> std::optional<std::string_view> {
        const auto n = node_of(cap);
        if(!n) return std::nullopt;
        const size_t a = ts_node_start_byte(*n);
        const size_t len = ts_node_end_byte(*n) - a;
        const std::string_view c = _pt->chunk_at(a);
        if(c.size() >= len) return c.substr(0, len);
        scratch = _pt->text(a, len);
        return std::string_view(scratch);
    };
    std::string scratch_l, scratch_r;
    auto kind_in = [](const Pred& p, const char* t) {
        return std::ranges::find(p.any, std::string_view(t)) != p.any.end();
    };
    for(const Pred& p : preds[m.pattern_index]) {
        bool ok = true;
        switch(p.op) {
            case Pred::KindEq:
            case Pred::HasParent:
            case Pred::HasAncestor: {
                const auto n = node_of(p.cap);
                if(!n) continue;
                if(p.op == Pred::KindEq) ok = kind_in(p, ts_node_type(*n));
                else if(p.op == Pred::HasParent) {
                    const TSNode par = ts_node_parent(*n);
                    ok = !ts_node_is_null(par) && kind_in(p, ts_node_type(par));
                } else {
                    ok = false;
                    for(TSNode a = ts_node_parent(*n);
                        !ok && !ts_node_is_null(a);
                        a = ts_node_parent(a))
                        ok = kind_in(p, ts_node_type(a));
                }
                break;
            }
            case Pred::Eq: {
                const auto lhs = text_of(p.cap, scratch_l);
                if(!lhs) continue;
                const auto rhs = p.rhs_is_cap
                                     ? text_of(p.rhs_cap, scratch_r)
                                     : std::optional<std::string_view>(p.rhs);
                ok = !rhs || *lhs == *rhs;
                break;
            }
            case Pred::Match: {
                if(p.re_bad) {  // unusable pattern: never matches
                    ok = false;
                    break;
                }
                if(!p.re) {
                    try {
                        p.re.emplace(p.pat,
                                     std::regex::ECMAScript |
                                         std::regex::optimize);
                    } catch(...) {
                        p.re_bad = true;
                        ok = false;
                        break;
                    }
                }
                const auto lhs = text_of(p.cap, scratch_l);
                if(!lhs) continue;
                constexpr size_t kMemoMaxText = 256, kMemoMaxEntries = 4096;
                const auto run = [&] {
                    return std::regex_search(
                        lhs->data(), lhs->data() + lhs->size(), *p.re);
                };
                if(lhs->size() > kMemoMaxText) {
                    ok = run();
                } else if(const auto it = p.memo.find(*lhs);
                          it != p.memo.end()) {
                    ok = it->second;
                } else {
                    ok = run();
                    if(p.memo.size() >= kMemoMaxEntries) p.memo.clear();
                    p.memo.emplace(std::string(*lhs), ok);
                }
                break;
            }
            case Pred::Contains: {
                const auto lhs = text_of(p.cap, scratch_l);
                if(!lhs) continue;
                ok = std::ranges::any_of(p.any, [&](const std::string& s) {
                    return lhs->contains(s);
                });
                break;
            }
            case Pred::AnyOf: {
                const auto lhs = text_of(p.cap, scratch_l);
                if(!lhs) continue;
                ok = std::ranges::find(p.any, *lhs) != p.any.end();
                break;
            }
        }
        if(ok == p.negate) return false;
    }
    return true;
}

void Syntax::drop_tree() {
    if(_tree) ts_tree_delete(_tree);
    _tree = nullptr;
    ++_gen;
}

void Syntax::on_edit(const TextEdit& e) {
    if(!_tree) return;
    const auto pt32 = [](const LineCol& p) {
        return TSPoint{static_cast<uint32_t>(p.line),
                       static_cast<uint32_t>(p.col)};
    };
    const TSInputEdit ie{static_cast<uint32_t>(e.start),
                         static_cast<uint32_t>(e.old_end),
                         static_cast<uint32_t>(e.new_end),
                         pt32(e.start_pt),
                         pt32(e.old_end_pt),
                         pt32(e.new_end_pt)};
    ts_tree_edit(_tree, &ie);
    ++_gen;  // nodes taken before this edit now point at shifted data
    cache_apply_edit(e);
    _edited = true;
}

void Syntax::update(PieceTable& pt, bool trailing_nl) {
    _pt = &pt;
    if(_defer) return;
    if(_name.empty()) {
        _edited = false;
        return;
    }

    if(_tree && trailing_nl != _nl) drop_tree();
    if(pt.revision() != _seen_rev && !_edited) drop_tree();
    _edited = false;
    if(pt.revision() == _seen_rev) return;
    parse(pt, trailing_nl);
}

void Syntax::cache_erase_range(size_t lo, size_t hi) {
    auto it = _span_cache.upper_bound(lo);
    if(it != _span_cache.begin()) {
        const auto prev = std::prev(it);
        if(prev->first + prev->second.len >= lo) it = prev;
    }
    while(it != _span_cache.end() && it->first <= hi)
        it = _span_cache.erase(it);
}

void Syntax::cache_apply_edit(const TextEdit& e) {
    cache_erase_range(e.start, e.old_end);
    if(e.new_end == e.old_end || _span_cache.empty()) return;
    auto it = _span_cache.upper_bound(e.old_end);
    std::vector<std::map<size_t, CacheLine>::node_type> moved;
    while(it != _span_cache.end()) moved.push_back(_span_cache.extract(it++));
    for(auto& n : moved) {
        n.key() = n.key() - e.old_end + e.new_end;
        _span_cache.insert(std::move(n));
    }
}

const std::vector<Span>& Syntax::base_spans(size_t ls, size_t len) {
    static const std::vector<Span> none;
    if(!_tree || !_adopted || !_c->q || len == 0) return none;
    if(const auto it = _span_cache.find(ls);
       it != _span_cache.end() && it->second.len == len)
        return it->second.spans;
    if(_span_cache.size() >= kSpanCacheCap) _span_cache.clear();
    const auto [it, inserted] = _span_cache.insert_or_assign(
        ls, CacheLine{len, compute_spans(ls, len)});
    (void)inserted;
    return it->second.spans;
}

void Syntax::rb_emit(size_t s, size_t e, size_t depth) {
    if(s < e && s >= _rb_lo && s < _rb_hi)
        _rb.push_back({s, static_cast<uint32_t>(depth)});
}

void Syntax::rb_walk(TSTreeCursor& c,
                     size_t d,
                     bool generic,
                     std::string_view self) {
    if(!ts_tree_cursor_goto_first_child(&c)) return;
    const bool in_tag = is_html_tag(self), in_elem = is_html_elem(self);
    std::string st;
    do {
        const TSNode n = ts_tree_cursor_current_node(&c);
        const size_t s = ts_node_start_byte(n), e = ts_node_end_byte(n);
        if(s >= _rb_hi) break;
        const std::string_view nt = ts_node_type(n);
        if(in_tag) {
            // `<`, `</`, `>`, `/>` and the tag name all take the element's
            // depth; one byte at a time since a Delim is a single cell
            if(nt == "<" || nt == "</" || nt == ">" || nt == "/>" ||
               nt == "tag_name" || nt == "Name")
                for(size_t b = s; b < e; ++b) rb_emit(b, b + 1, d);
            continue;
        }
        if(ts_node_is_named(n)) {
            if(e > _rb_lo)
                rb_walk(c,
                        d + st.size() + (in_elem && !is_html_tag(nt) ? 1 : 0),
                        is_generic(nt),
                        nt);
            continue;
        }
        const char* t = ts_node_type(n);
        if(!t[0] || t[1]) continue;
        switch(t[0]) {
            case '<':
                if(!generic) break;
                [[fallthrough]];
            case '(':
            case '[':
            case '{':
                rb_emit(s, e, d + st.size());
                st.push_back(t[0]);
                break;
            case ')':
            case ']':
            case '}':
            case '>': {
                const char o = t[0] == ')'   ? '('
                               : t[0] == ']' ? '['
                               : t[0] == '}' ? '{'
                                             : '<';
                if(st.empty() || st.back() != o) break;
                st.pop_back();
                rb_emit(s, e, d + st.size());
                break;
            }
            default: break;
        }
    } while(ts_tree_cursor_goto_next_sibling(&c));
    ts_tree_cursor_goto_parent(&c);
}

void Syntax::rainbow_prepare(size_t lo, size_t hi) {
    if(!_tree || !opts.rainbow) {
        _rb.clear();
        _rb_gen = ~0ULL;
        return;
    }
    // The walk depends only on the tree and the visible range, and this runs
    // every frame: reuse the last result until one of them changes.
    if(_rb_gen == _gen && _rb_lo == lo && _rb_hi == hi) return;
    _rb.clear();
    _rb_gen = _gen;
    _rb_lo = lo;
    _rb_hi = hi;
    TSTreeCursor c = ts_tree_cursor_new(ts_tree_root_node(_tree));
    rb_walk(c, 0, false);
    ts_tree_cursor_delete(&c);
}

const std::vector<Span>& Syntax::line_spans(size_t ls, size_t len) {
    const std::vector<Span>& base = base_spans(ls, len);
    if(_rb.empty() || len == 0) return base;
    auto it = std::ranges::lower_bound(_rb, ls, {}, &Delim::byte);
    if(it == _rb.end() || it->byte >= ls + len) return base;
    _merged = base;
    const std::span<const uint32_t> user = theme_rainbow();
    for(; it != _rb.end() && it->byte < ls + len; ++it)
        paint(_merged,
              it->byte - ls,
              user.empty() ? kRainbow[it->depth % std::size(kRainbow)]
                           : user[it->depth % user.size()]);
    return _merged;
}

std::vector<Span> Syntax::compute_spans(size_t ls, size_t len) {
    std::vector<Span> out;
    if(!_tree || !_adopted || !_c->q || len == 0) return out;

    struct Cap {
        size_t s, e;
        uint64_t key;
        Style st;
        bool merge = false;
    };
    std::vector<Cap> caps;
    uint64_t seq = 0;
    const auto key =
        [&](uint64_t layer, const std::vector<int>& prio, uint32_t pat) {
            const uint64_t pr =
                pat < prio.size() ? uint64_t(prio[pat]) & 0xFFFF : 100;
            return (layer << 56) | (pr << 40) | (seq++ & 0xFFFFFFFFFFULL);
        };
    ts_query_cursor_set_byte_range(
        _qc, static_cast<uint32_t>(ls), static_cast<uint32_t>(ls + len));
    ts_query_cursor_exec(_qc, _c->q, ts_tree_root_node(_tree));

    TSQueryMatch m;
    uint32_t ci;
    // next_capture hands back the same match once per capture; its predicates
    // only need re-checking if it has gained captures since the last pass.
    uint32_t ok_id = UINT32_MAX;
    uint16_t ok_n = 0;
    while(ts_query_cursor_next_capture(_qc, &m, &ci)) {
        if(m.id != ok_id || m.capture_count != ok_n) {
            if(!eval(_c->preds, m)) {
                ts_query_cursor_remove_match(_qc, m.id);
                continue;
            }
            ok_id = m.id;
            ok_n = m.capture_count;
        }
        const TSQueryCapture& c = m.captures[ci];
        const auto& st = _cap_style[c.index];
        if(!st) continue;
        const size_t s = std::max<size_t>(ts_node_start_byte(c.node), ls);
        const size_t e = std::min<size_t>(ts_node_end_byte(c.node), ls + len);
        if(s < e)
            caps.push_back(
                {s - ls, e - ls, key(0, _c->prio, m.pattern_index), *st});
    }
    uint64_t order = 0;
    for(const Layer& L : _layers) {
        ++order;
        if(L.ranges.back().end_byte <= ls ||
           L.ranges.front().start_byte >= ls + len)
            continue;
        ts_query_cursor_set_byte_range(
            _qc, static_cast<uint32_t>(ls), static_cast<uint32_t>(ls + len));
        ts_query_cursor_exec(_qc, L.hl->c->q, ts_tree_root_node(L.tree));
        TSQueryMatch lm;
        uint32_t lci;
        uint32_t lok_id = UINT32_MAX;
        uint16_t lok_n = 0;
        while(ts_query_cursor_next_capture(_qc, &lm, &lci)) {
            if(lm.id != lok_id || lm.capture_count != lok_n) {
                if(!eval(L.hl->c->preds, lm)) {
                    ts_query_cursor_remove_match(_qc, lm.id);
                    continue;
                }
                lok_id = lm.id;
                lok_n = lm.capture_count;
            }
            const TSQueryCapture& c = lm.captures[lci];
            const auto& st = L.hl->cap_style[c.index];
            if(!st) continue;
            const size_t s = std::max<size_t>(ts_node_start_byte(c.node), ls);
            const size_t e =
                std::min<size_t>(ts_node_end_byte(c.node), ls + len);
            if(s < e)
                caps.push_back({s - ls,
                                e - ls,
                                key(order, L.hl->c->prio, lm.pattern_index),
                                *st,
                                true});
        }
    }
    std::ranges::stable_sort(caps, {}, &Cap::key);

    std::vector<Style> bytes(len);
    std::vector<char> has(len, 0);
    for(const Cap& c : caps)
        for(size_t i = c.s; i < c.e; ++i) {
            if(c.merge && has[i]) style_patch(bytes[i], c.st);
            else bytes[i] = c.st;
            has[i] = 1;
        }

    for(size_t i = 0; i < len;) {
        if(!has[i]) {
            ++i;
            continue;
        }
        size_t j = i + 1;
        while(j < len && has[j] && bytes[j] == bytes[i]) ++j;
        out.push_back({i, j, bytes[i]});
        i = j;
    }
    return out;
}

std::string Syntax::summary() const {
    if(!_err.empty()) return _err;
    if(!_tree) return {};
    const TSNode root = ts_tree_root_node(_tree);
    char* s = ts_node_string(root);
    std::string out = std::format("{} err={} {}",
                                  _name,
                                  ts_node_has_error(root),
                                  std::string_view(s).substr(0, 160));
    free(s);
    return out;
}

std::optional<Style> syntax_theme(std::string_view capture) {
    return theme_for(capture);
}

std::optional<std::vector<Span>> Syntax::highlight_text(std::string_view code) {
    wait(_c);
    adopt();
    if(_name.empty() || !_adopted || !_c->q) return std::nullopt;
    const PieceTable pt{code};
    parse(pt, false);
    std::optional<std::vector<Span>> out;
    if(_tree) out = compute_spans(0, code.size());
    drop_tree();  // the predicates above read `pt`; nothing may outlive it
    free_layers();
    _span_cache.clear();
    _pt = nullptr;
    return out;
}

std::optional<std::vector<Span>> syntax_highlight(std::string_view lang,
                                                  std::string_view code) {
    constexpr size_t kMaxCode = 32 * 1024;
    if(code.empty() || code.size() > kMaxCode) return std::nullopt;
    const std::string key = normalize_lang(std::string(lang));
    if(key.empty()) return std::nullopt;
    static std::map<std::string, std::unique_ptr<Syntax>> cache;
    auto it = cache.find(key);
    if(it == cache.end()) {
        auto s = std::make_unique<Syntax>();
        s->set_sync(true);  // a hover popup wants colours on its first draw
        // A failure is not cached: :TSInstall may add the grammar later.
        if(!s->attach_lang(key)) return std::nullopt;
        it = cache.emplace(key, std::move(s)).first;
    }
    return it->second->highlight_text(code);
}

// ---- folds -----------------------------------------------------------------

namespace {
// Body nodes per language. Names a grammar doesn't have are skipped (checked
// against the language), so one list can serve several grammar versions.
struct FoldKinds {
    std::string_view lang, kinds;
};
const FoldKinds kFoldKinds[] = {
    {"c",
     "compound_statement field_declaration_list enumerator_list "
     "initializer_list"                                                 },
    {"cpp",
     "compound_statement field_declaration_list enumerator_list "
     "initializer_list declaration_list"                                },
    {"rust",
     "block declaration_list field_declaration_list enum_variant_list "
     "match_block field_initializer_list"                               },
    {"java",
     "block class_body interface_body enum_body switch_block "
     "constructor_body annotation_type_body array_initializer"          },
    {"kotlin",
     "function_body class_body enum_class_body "
     "control_structure_body lambda_literal"                            },
    {"lua",        "block table_constructor"                            },
    {"python",     "block"                                              },
    {"go",         "block field_declaration_list literal_value"         },
    {"javascript", "statement_block class_body switch_body object array"},
    {"typescript",
     "statement_block class_body switch_body object array "
     "interface_body enum_body object_type"                             },
    {"tsx",
     "statement_block class_body switch_body object array "
     "interface_body enum_body object_type"                             },
    {"c_sharp",
     "block declaration_list switch_body "
     "enum_member_declaration_list initializer_expression"              },
    {"qml",        "ui_object_initializer statement_block"              },
    {"json",       "object array"                                       },
};
}  // namespace

bool Syntax::fold_ranges(std::vector<fold::Raw>& out,
                         const std::string& override_src) const {
    if(!_tree || !_pt) return false;
    const TSLanguage* lang = ts_tree_language(_tree);
    std::string src = override_src;
    if(src.empty()) {
        std::string alts;
        for(const FoldKinds& k : kFoldKinds) {
            if(k.lang != _name) continue;
            size_t i = 0;
            while(i < k.kinds.size()) {
                size_t j = k.kinds.find(' ', i);
                if(j == std::string_view::npos) j = k.kinds.size();
                const std::string_view n = k.kinds.substr(i, j - i);
                if(!n.empty() &&
                   ts_language_symbol_for_name(
                       lang, n.data(), static_cast<uint32_t>(n.size()), true))
                    alts += std::format(" ({})", n);
                i = j + 1;
            }
        }
        if(alts.empty()) return true;
        src = std::format("[{} ] @fold", alts);
    }
    uint32_t off = 0;
    TSQueryError et{};
    TSQuery* q = ts_query_new(
        lang, src.data(), static_cast<uint32_t>(src.size()), &off, &et);
    if(!q) return true;
    TSQueryCursor* qc = ts_query_cursor_new();
    ts_query_cursor_exec(qc, q, ts_tree_root_node(_tree));
    TSQueryMatch m;
    while(ts_query_cursor_next_match(qc, &m)) {
        for(uint16_t i = 0; i < m.capture_count; ++i) {
            uint32_t n = 0;
            const char* c =
                ts_query_capture_name_for_id(q, m.captures[i].index, &n);
            if(std::string_view(c, n).substr(0, 4) != "fold") continue;
            const TSNode node = m.captures[i].node;
            const TSPoint sp = ts_node_start_point(node);
            const TSPoint ep = ts_node_end_point(node);
            int head = static_cast<int>(sp.row);
            int end = static_cast<int>(ep.row);
            if(ep.column == 0 && end > head) --end;  // ends with its newline
            if(head >
               0) {  // the node starts its line: fold under the line above
                const size_t ls = _pt->line_start(sp.row);
                const size_t sb = ts_node_start_byte(node);
                if(sb >= ls) {
                    const std::string pre = _pt->text(ls, sb - ls);
                    if(pre.find_first_not_of(" \t") == std::string::npos)
                        --head;
                }
            }
            if(end > head) out.push_back({head, end});
        }
    }
    ts_query_cursor_delete(qc);
    ts_query_delete(q);
    return true;
}
