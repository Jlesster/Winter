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

#include "options.hpp"
#include "editor.hpp"
#include "fold_buf.hpp"
#include "num.hpp"
#include "strutil.hpp"

#include <algorithm>
#include <charconv>
#include <cstddef>
#include <format>
#include <optional>
#include <sstream>
#include <string_view>

Options opts;

namespace {

enum class Kind { Int, Bool, CursorSpec, BorderStyle, NumFormats };

struct Opt {
    const char* name;
    const char* alias;  // "" = none
    Kind kind;
    void* ptr;   // int* or bool*
    int lo, hi;  // allowed range for ints
};

Opt kTable[] = {
    {"tabstop",           "ts",      Kind::Int,         &opts.tab_stop,             1,  16    },
    {"shiftwidth",        "sw",      Kind::Int,         &opts.shift_width,          1,  16    },
    {"expandtab",         "et",      Kind::Bool,        &opts.expand_tab,           0,  1     },
    {"cursor",            "",        Kind::CursorSpec,  nullptr,                    0,  0     },
    {"cursor_inverse",    "",        Kind::Bool,        &opts.cursor_inverse,       0,  1     },
    {"number",            "nu",      Kind::Bool,        &opts.number,               0,  1     },
    {"relativenumber",    "rnu",     Kind::Bool,        &opts.relative_number,      0,  1     },
    {"numberwidth",       "nuw",     Kind::Int,         &opts.number_width,         1,  10    },
    {"rainbow",           "rb",      Kind::Bool,        &opts.rainbow,              0,  1     },
    {"diagnostics",       "diag",    Kind::Bool,        &opts.diagnostics,          0,  1     },
    {"diag_virtual_text", "",        Kind::Bool,        &opts.diag_virtual_text,    0,  1     },
    {"diag_undercurl",    "",        Kind::Bool,        &opts.diag_undercurl,       0,  1     },
    {"diag_severity",     "",        Kind::Int,         &opts.diag_severity,        1,  4     },
    {"scrolloff",         "so",      Kind::Int,         &opts.scrolloff,            0,  999   },
    {"foldminlines",      "fml",     Kind::Int,         &fold_config().minlines,    1,  100   },
    {"foldlevelstart",    "fls",     Kind::Int,         &fold_config().levelstart,  -1, 99    },
    {"foldcloser",        "",        Kind::Int,         &fold_config().text_closer, 0,  1     },
    {"scrolleof",         "",        Kind::Bool,        &opts.scrolleof,            0,  1     },
    {"history",           "hi",      Kind::Int,         &opts.history,              0,  10000 },
    {"remember_cursor",   "",        Kind::Bool,        &opts.remember_cursor,      0,  1     },
    {"undofile",          "udf",     Kind::Bool,        &opts.undofile,             0,  1     },
    {"undolevels",        "ul",      Kind::Int,         &opts.undo_levels,          0,  100000},
    {"formatonsave",      "fos",     Kind::Bool,        &opts.format_on_save,       0,  1     },
    {"formattimeout",     "fto",     Kind::Int,         &opts.format_timeout,       50, 60000 },
    {"timeoutlen",        "tm",      Kind::Int,         &opts.timeoutlen,           0,  60000 },
    {"hlsearch",          "hls",     Kind::Bool,        &opts.hlsearch,             0,  1     },
    {"paste_indent",      "pi",      Kind::Bool,        &opts.paste_indent,         0,  1     },
    {"nerdicons",         "ni",      Kind::Bool,        &opts.nerdicons,            0,  1     },
    {"doc_breaks",        "dbr",     Kind::Bool,        &opts.doc_breaks,           0,  1     },
    {"doc_table_width",   "dtw",     Kind::Int,         &opts.doc_table_width,      0,  500   },
    {"border",            "bs",      Kind::BorderStyle, &opts.border,               0,  0     },
    {"wrap",              "",        Kind::Bool,        &opts.wrap,                 0,  0     },
    {"wrap_indicator",    "wrapind", Kind::Bool,        &opts.wrap_indicator,       0,  1     },
    {"indent_leads",      "ileads",  Kind::Bool,        &opts.indent_leads,         0,  1     },
    {"indent_engine",     "ie",      Kind::Int,         &opts.indent_engine,        0,  2     },
    {"semantic_tokens",   "sem",     Kind::Bool,        &opts.semantic_tokens,      0,  0     },
    {"colorhl",           "chl",     Kind::Bool,        &opts.colorhl,              0,  1     },
    {"treewidth",         "",        Kind::Int,         &opts.tree_width,           10, 80    },
    {"ts_autoinstall",    "",        Kind::Int,         &opts.ts_autoinstall,       0,  1     },
    {"lsp_auto_enable",   "",        Kind::Bool,        &opts.lsp_auto_enable,      0,  1     },
    {"tmux_nav",          "",        Kind::Int,         &opts.tmux_nav,             0,  1     },
    {"tmux_wrap",         "",        Kind::Int,         &opts.tmux_wrap,            0,  1     },
    {"resize_step",       "",        Kind::Int,         &opts.resize_step,          1,  50    },
    {"output_mode",       "",        Kind::Int,         &opts.output_mode,          0,  2     },
    {"output_height",     "",        Kind::Int,         &opts.output_height,        3,  50    },
    {"output_auto",       "",        Kind::Int,         &opts.output_auto,          0,  2     },
    {"treeicons",         "ti",      Kind::Bool,        &opts.tree_icons,           0,  1     },
    {"treehidden",        "",        Kind::Bool,        &opts.tree_hidden,          0,  1     },
    {"treefollow",        "",        Kind::Bool,        &opts.tree_follow,          0,  1     },
    {"treegit",           "",        Kind::Bool,        &opts.tree_git,             0,  1     },
    {"treegitnames",      "",        Kind::Bool,        &opts.tree_git_names,       0,  1     },
    {"cursorline",        "cul",     Kind::Bool,        &opts.cursorline,           0,  1     },
    {"matchparen",        "mp",      Kind::Bool,        &opts.matchparen,           0,  1     },
    {"hltrailing",        "hlt",     Kind::Bool,        &opts.hl_trailing,          0,  1     },
    {"colorcolumn",       "cc",      Kind::Int,         &opts.colorcolumn,          0,  500   },
    {"hlreference",       "hlr",     Kind::Bool,        &opts.hl_reference,         0,  1     },
    {"indentnamespace",   "inam",    Kind::Int,         &opts.indent_namespace,     0,  2     },
    {"indentcase",        "icase",   Kind::Int,         &opts.indent_case,          0,  2     },
    {"hotreload",         "hr",      Kind::Bool,        &opts.hot_reload,           0,  1     },
    {"save_html",         "",        Kind::Bool,        &opts.save_html,            0,  1     },
    {"numformats",        "nf",      Kind::NumFormats,  &opts.numformats,           0,  0     },
};

std::optional<CursorStyle> parse_cursor(std::string_view v) {
    CursorStyle c;
    if(v.ends_with("-blink")) {
        c.blink = true;
        v.remove_suffix(6);
    }
    if(v == "default") c.shape = CursorShape::Default;
    else if(v == "block") c.shape = CursorShape::Block;
    else if(v == "underline") c.shape = CursorShape::Underline;
    else if(v == "bar" || v == "beam") c.shape = CursorShape::Bar;
    else return std::nullopt;
    if(c.shape == CursorShape::Default && c.blink) return std::nullopt;
    return c;
}

Opt* find(std::string_view name) {
    for(Opt& o : kTable)
        if(name == o.name || (*o.alias && name == o.alias)) return &o;
    return nullptr;
}

std::optional<bool> parse_bool(std::string_view v) {
    if(v == "true" || v == "1" || v == "on" || v == "yes") return true;
    if(v == "false" || v == "0" || v == "off" || v == "no") return false;
    return std::nullopt;
}

std::string show_cursor(const CursorStyle& c) {
    static constexpr const char* names[] = {
        "default", "block", "underline", "bar"};
    return std::string(names[static_cast<int>(c.shape)]) +
           (c.blink ? "-blink" : "");
}

struct CursorSet {
    CursorStyle n, v, i, r;
};

using strutil::trim;

std::optional<CursorSet> parse_cursor_spec(std::string_view spec) {
    CursorSet out{opts.cursor_normal,
                  opts.cursor_visual,
                  opts.cursor_insert,
                  opts.cursor_replace};
    std::string low(spec);
    std::ranges::transform(low, low.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    std::string_view rest = low;
    while(!rest.empty()) {
        const size_t semi = rest.find(';');
        const std::string_view entry = trim(rest.substr(0, semi));
        rest = semi == std::string_view::npos ? std::string_view{}
                                              : rest.substr(semi + 1);
        if(entry.empty()) continue;
        const size_t colon = entry.find(':');
        if(colon == std::string_view::npos) return std::nullopt;
        const std::string_view mode = trim(entry.substr(0, colon));
        const auto style = parse_cursor(trim(entry.substr(colon + 1)));
        if(!style) return std::nullopt;
        if(mode == "n") out.n = *style;
        else if(mode == "v") out.v = *style;
        else if(mode == "i") out.i = *style;
        else if(mode == "r") out.r = *style;
        else return std::nullopt;
    }
    return out;
}

std::string show_cursor_spec() {
    return "n:" + show_cursor(opts.cursor_normal) +
           ";v:" + show_cursor(opts.cursor_visual) +
           ";i:" + show_cursor(opts.cursor_insert) +
           ";r:" + show_cursor(opts.cursor_replace);
}

std::string show(const Opt& o) {
    switch(o.kind) {
        case Kind::Bool: return *static_cast<bool*>(o.ptr) ? "true" : "false";
        case Kind::CursorSpec: return show_cursor_spec();
        case Kind::BorderStyle: {
            static constexpr const char* n[] = {
                "rounded", "straight", "double", "block"};
            return n[static_cast<int>(opts.border)];
        }
        case Kind::NumFormats: return num::format_formats(opts.numformats);
        case Kind::Int: break;
    }
    return std::to_string(*static_cast<int*>(o.ptr));
}

}  // namespace

std::optional<Border> border_from_name(std::string_view s) {
    if(s == "rounded") return Border::Rounded;
    if(s == "straight") return Border::Straight;
    if(s == "double") return Border::Double;
    if(s == "block") return Border::Block;
    return std::nullopt;
}

OptResult set_option(std::string_view name, std::string_view value) {
    Opt* o = find(name);
    if(!o) return OptResult::Unknown;
    if(o->kind == Kind::Bool) {
        const auto b = parse_bool(value);
        if(!b) return OptResult::BadValue;
        *static_cast<bool*>(o->ptr) = *b;
        return OptResult::Ok;
    }
    if(o->kind == Kind::CursorSpec) {
        const auto c = parse_cursor_spec(value);
        if(!c) return OptResult::BadValue;
        opts.cursor_normal = c->n;
        opts.cursor_visual = c->v;
        opts.cursor_insert = c->i;
        opts.cursor_replace = c->r;
        return OptResult::Ok;
    }
    if(o->kind == Kind::BorderStyle) {
        const auto b = border_from_name(value);
        if(!b) return OptResult::BadValue;
        opts.border = *b;
        return OptResult::Ok;
    }
    if(o->kind == Kind::NumFormats) {
        const auto f = num::parse_formats(value);
        if(!f) return OptResult::BadValue;
        opts.numformats = *f;
        return OptResult::Ok;
    }
    int n = 0;
    const auto [end, ec] =
        std::from_chars(value.data(), value.data() + value.size(), n);
    if(ec != std::errc{} || end != value.data() + value.size() || n < o->lo ||
       n > o->hi)
        return OptResult::BadValue;
    *static_cast<int*>(o->ptr) = n;
    return OptResult::Ok;
}

std::optional<std::string> get_option(std::string_view name) {
    const Opt* o = find(name);
    if(!o) return std::nullopt;
    return show(*o);
}

std::optional<OptInfo> option_info(std::string_view name) {
    const Opt* o = find(name);
    if(!o) return std::nullopt;
    OptInfo i{.name = o->name, .alias = o->alias};
    switch(o->kind) {
        case Kind::Bool: i.type = "boolean"; break;
        case Kind::Int:
            i.type = "integer";
            i.lo = o->lo;
            i.hi = o->hi;
            break;
        case Kind::CursorSpec: i.type = "cursor"; break;
        case Kind::BorderStyle: i.type = "border"; break;
        case Kind::NumFormats: i.type = "numformats"; break;
    }
    return i;
}

std::vector<std::string_view> option_names() {
    std::vector<std::string_view> out;
    for(const Opt& o : kTable) out.push_back(o.name);
    return out;
}

std::string apply_set_command(std::string_view args) {
    std::vector<std::string> msgs;
    std::istringstream in{std::string(args)};
    std::string tok;
    while(in >> tok) {
        std::string_view t = tok;
        if(t.ends_with('!')) {  // number
            t.remove_suffix(1);
            Opt* o = find(t);
            if(o && o->kind == Kind::Bool) {
                bool* b = static_cast<bool*>(o->ptr);
                *b = !*b;
            } else {
                msgs.push_back(std::format("Not a toggle option: {}", t));
            }
        } else if(t.ends_with('?')) {  // query
            t.remove_suffix(1);
            if(const auto v = get_option(t))
                msgs.push_back(std::format("{}={}", t, *v));
            else msgs.push_back(std::format("Unknown option: {}", t));
        } else if(const auto eq = t.find('='); eq != std::string_view::npos) {
            const auto name = t.substr(0, eq), value = t.substr(eq + 1);
            switch(set_option(name, value)) {
                case OptResult::Ok: break;
                case OptResult::Unknown:
                    msgs.push_back(std::format("Unknown option: {}", name));
                    break;
                case OptResult::BadValue:
                    msgs.push_back(
                        std::format("Invalid value for {}: {}", name, value));
                    break;
            }
        } else {  // bare word: "expandtab", "noexpandtab", or "tabstop" (show
                  // it)
            const Opt* o = find(t);
            const Opt* neg = t.starts_with("no") ? find(t.substr(2)) : nullptr;
            if(o && o->kind == Kind::Bool) set_option(t, "true");
            else if(neg && neg->kind == Kind::Bool)
                set_option(t.substr(2), "false");
            else if(o) msgs.push_back(std::format("{}={}", t, show(*o)));
            else msgs.push_back(std::format("Unknown option: {}", t));
        }
    }
    std::string out;
    for(size_t i = 0; i < msgs.size(); ++i) out += (i ? ", " : "") + msgs[i];
    return out;
}

int opt_ts() {
    if(!E.buffers.empty())
        if(const auto& v = E.buf().bo.tab_stop) return *v;
    return opts.tab_stop;
}

int opt_sw() {
    if(!E.buffers.empty())
        if(const auto& v = E.buf().bo.shift_width) return *v;
    return opts.shift_width;
}

bool opt_et() {
    if(!E.buffers.empty())
        if(const auto& v = E.buf().bo.expand_tab) return *v;
    return opts.expand_tab;
}

OptResult
set_option_local(Buffer& b, std::string_view name, std::string_view value) {
    const Opt* o = find(name);
    if(!o) return OptResult::Unknown;
    if(o->ptr == &opts.expand_tab) {
        const auto v = parse_bool(value);
        if(!v) return OptResult::BadValue;
        b.bo.expand_tab = *v;
        return OptResult::Ok;
    }
    std::optional<int>* slot = o->ptr == &opts.tab_stop      ? &b.bo.tab_stop
                               : o->ptr == &opts.shift_width ? &b.bo.shift_width
                                                             : nullptr;
    if(!slot) return OptResult::NotLocal;
    int n = 0;
    const auto [end, ec] =
        std::from_chars(value.data(), value.data() + value.size(), n);
    if(ec != std::errc{} || end != value.data() + value.size() || n < o->lo ||
       n > o->hi)
        return OptResult::BadValue;
    *slot = n;
    b.indent.on_edit(
        TextEdit{.reset = true});  // cached indent state used the old width
    return OptResult::Ok;
}

std::optional<std::string> get_option_local(const Buffer& b,
                                            std::string_view name) {
    const Opt* o = find(name);
    if(!o) return std::nullopt;
    if(o->ptr == &opts.tab_stop && b.bo.tab_stop)
        return std::to_string(*b.bo.tab_stop);
    if(o->ptr == &opts.shift_width && b.bo.shift_width)
        return std::to_string(*b.bo.shift_width);
    if(o->ptr == &opts.expand_tab && b.bo.expand_tab)
        return *b.bo.expand_tab ? "true" : "false";
    return show(*o);
}
