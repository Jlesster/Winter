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

#ifndef WINTER_CONFDIR
#define WINTER_CONFDIR "/etc/xdg/winter"
#endif
#include "script.hpp"
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <format>
#include <lua.hpp>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include "buffer.hpp"
#include "buflist.hpp"
#include "columns.hpp"
#include "command.hpp"
#include "comment.hpp"
#include "core.hpp"
#include "diag.hpp"
#include "editor.hpp"
#include "events.hpp"
#include "file.hpp"
#include "fold_buf.hpp"
#include "glyphs.hpp"
#include "inputbox.hpp"
#include "job.hpp"
#include "json.hpp"
#include "jumplist.hpp"
#include "keys.hpp"
#include "loop.hpp"
#include "lsp_actions.hpp"
#include "lsp_config.hpp"
#include "lsp_nav.hpp"
#include "lsp_rename.hpp"
#include "lsp_sync.hpp"
#include "lua_json.hpp"
#include "motion.hpp"
#include "normal.hpp"
#include "options.hpp"
#include "overlay.hpp"
#include "picker.hpp"
#include "registry.hpp"
#include "script_internal.hpp"
#include "snippet.hpp"
#include "statusline.hpp"
#include "syntax.hpp"
#include "theme.hpp"
#include "utf8.hpp"
#include "virt.hpp"

#include <set>
#include <vector>

#include "events.hpp"
#include "loop.hpp"
#include "terminal.hpp"
#include "watch.hpp"

namespace {

lua_State* g_L = nullptr;
std::string g_last_error;
int g_call_depth = 0;  // Lua calls currently on the stack; a reload waits for 0

void report(const char* msg) {
    g_last_error = msg ? msg : "(unknown error)";
    const std::string first = g_last_error.substr(0, g_last_error.find('\n'));
    editor_set_status_message("Lua: {}",
                              first);  // one line; full text kept above
}

int traceback_handler(lua_State* L) {
    const char* msg = lua_tostring(L, 1);
    luaL_traceback(L, L, msg ? msg : "(error object is not a string)", 1);
    return 1;
}

// the function and its `nargs` arguments are on the stack; call it protected
bool call(int nargs, int nresults = 0) {
    const int base = lua_gettop(g_L) - nargs;
    lua_pushcfunction(g_L, traceback_handler);
    lua_insert(g_L, base);
    ++g_call_depth;
    const int rc = lua_pcall(g_L, nargs, nresults, base);
    --g_call_depth;
    lua_remove(g_L, base);
    if(rc != LUA_OK) {
        report(lua_tostring(g_L, -1));
        lua_pop(g_L, 1);
        return false;
    }
    return true;
}

// helper to add */themes dirs to lua's require() search path
void prepend_package_path(std::string_view dir) {
    lua_getglobal(g_L, "package");
    lua_getfield(g_L, -1, "path");
    const char* old = lua_tostring(g_L, -1);
    const std::string next =
        std::format("{}/?.lua;{}/?/init.lua;{}", dir, dir, old ? old : "");
    lua_pop(g_L, 1);
    lua_pushlstring(g_L, next.data(), next.size());
    lua_setfield(g_L, -2, "path");
    lua_pop(g_L, 1);
}

// keep a Lua function alive by parking it in Lua's registry
int ref_function(lua_State* L, int idx) {
    lua_pushvalue(L, idx);
    return luaL_ref(L, LUA_REGISTRYINDEX);
}

// tostring() of every argument, tab-separated. Used by print and :lua.
int join_values(lua_State* L) {
    const int n = lua_gettop(L);
    luaL_Buffer b;  // Lua's own buffer: no C++ objects
    luaL_buffinit(L, &b);
    for(int i = 1; i <= n; ++i) {
        if(i > 1) luaL_addchar(&b, '\t');
        luaL_tolstring(L, i, nullptr);  // may call __tostring, which may error
        luaL_addvalue(&b);
    }
    luaL_pushresult(&b);
    return 1;
}

// buffer an `opt_local` write lands on: the buffer the running event is about
// (file_type fires before the new buffer is current), else the current one
Buffer* opt_target() {
    if(Buffer* b = events_buf()) return b;
    return E.buffers.empty() ? nullptr : &E.buf();
}

int opt_index_impl(lua_State* L, bool local) {
    const char* name = luaL_checkstring(L, 2);
    Buffer* target = local ? opt_target() : nullptr;
    if(local && !target) return luaL_error(L, "no buffer");
    {
        const auto v =
            local ? get_option_local(*target, name) : get_option(name);
        if(v) {
            if(*v == "true") lua_pushboolean(L, 1);
            else if(*v == "false") lua_pushboolean(L, 0);
            else if(!v->empty() &&
                    std::isdigit(static_cast<unsigned char>(v->front())))
                lua_pushinteger(L, std::atoll(v->c_str()));
            else lua_pushstring(L, v->c_str());
            return 1;
        }
    }
    return luaL_error(L, "unknown option '%s'", name);
}

int opt_newindex_impl(lua_State* L, bool local) {
    const char* name = luaL_checkstring(L, 2);
    const int t = lua_type(L, 3);
    if(t != LUA_TBOOLEAN && t != LUA_TNUMBER && t != LUA_TSTRING)
        return luaL_argerror(L, 3, "expected number, boolean or string");
    Buffer* target = local ? opt_target() : nullptr;
    if(local && !target) return luaL_error(L, "no buffer");

    OptResult r;
    {
        std::string value;
        if(t == LUA_TBOOLEAN) value = lua_toboolean(L, 3) ? "true" : "false";
        else if(t == LUA_TNUMBER) {
            const double d = lua_tonumber(L, 3);
            value = d == std::floor(d)
                        ? std::to_string(static_cast<long long>(d))
                        : std::to_string(d);
        } else value = lua_tostring(L, 3);
        r = local ? set_option_local(*target, name, value)
                  : set_option(name, value);
    }
    if(r == OptResult::Unknown)
        return luaL_error(L, "unknown option '%s'", name);
    if(r == OptResult::NotLocal)
        return luaL_error(
            L, "option '%s' has no buffer-local form (use winter.opt)", name);
    if(r == OptResult::BadValue) {
        lua_pushvalue(L, 3);
        return luaL_error(L,
                          "invalid value for '%s': '%s'",
                          name,
                          luaL_tolstring(L, -1, nullptr));
    }
    return 0;
}

int opt_index(lua_State* L) { return opt_index_impl(L, false); }
int opt_newindex(lua_State* L) { return opt_newindex_impl(L, false); }
int optl_index(lua_State* L) { return opt_index_impl(L, true); }
int optl_newindex(lua_State* L) { return opt_newindex_impl(L, true); }

// winter.<field> = proxy table whose reads/writes go through idx/nidx
void set_opt_table(const char* field, lua_CFunction idx, lua_CFunction nidx) {
    lua_newtable(g_L);  // proxy
    lua_newtable(g_L);  // its metatable
    lua_pushcfunction(g_L, idx);
    lua_setfield(g_L, -2, "__index");
    lua_pushcfunction(g_L, nidx);
    lua_setfield(g_L, -2, "__newindex");
    lua_setmetatable(g_L, -2);
    lua_setfield(g_L, -2, field);
}

int l_snippet(lua_State* L) {
    size_t n;
    const char* s = luaL_checklstring(L, 1, &n);
    lua_pushboolean(L, snippet_expand(std::string_view(s, n)));
    return 1;
}

int l_snippet_add(lua_State* L) {
    size_t tn, bn;
    const char* t = luaL_checklstring(L, 1, &tn);
    const char* b = luaL_checklstring(L, 2, &bn);
    snippet_add(std::string(t, tn), std::string(b, bn));
    return 0;
}

int l_status(lua_State* L) {
    size_t n;
    const char* s = luaL_checklstring(L, 1, &n);
    editor_set_status_message("{}", std::string_view(s, n));
    return 0;
}

int l_comment(lua_State* L) {
    const char* lang = luaL_checkstring(L, 1);
    const char* a = luaL_checkstring(L, 2);
    const char* b = luaL_optstring(L, 3, nullptr);
    comment_register(lang,
                     b ? CommentStyle{"", a, b} : CommentStyle{a, "", ""});
    return 0;
}

// winter.tree.icons({ lua = "\u{e620}", zig = "\u{e6a9}" })
int l_tree_icons(lua_State* L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    lua_pushnil(L);
    while(lua_next(L, 1)) {
        if(lua_type(L, -2) != LUA_TSTRING || lua_type(L, -1) != LUA_TSTRING)
            return luaL_error(L, "winter.tree.icons: { ext = \"glyph\", ... }");
        size_t kn, vn;
        const char* k = lua_tolstring(L, -2, &kn);
        const char* v = lua_tolstring(L, -1, &vn);
        tree_icon_set({k, kn}, {v, vn});
        lua_pop(L, 1);
    }
    return 0;
}
const luaL_Reg kTreeLua[] = {
    {"icons", l_tree_icons},
    {nullptr, nullptr     }
};

int l_print(lua_State* L) {
    const int n = lua_gettop(L);
    lua_pushcfunction(L, join_values);
    lua_insert(L, 1);
    lua_call(L, n, 1);
    editor_set_status_message("{}", lua_tostring(L, -1));
    return 0;
}

int lsp_index(lua_State* L) {
    if(lua_type(L, 2) == LUA_TSTRING &&
       std::string_view(lua_tostring(L, 2)) == "auto_enable") {
        const auto v = get_option("lsp_auto_enable");
        lua_pushboolean(L, v && *v == "true");
        return 1;
    }
    lua_pushnil(L);
    return 1;
}

int lsp_newindex(lua_State* L) {
    if(lua_type(L, 2) == LUA_TSTRING &&
       std::string_view(lua_tostring(L, 2)) == "auto_enable") {
        luaL_checktype(L, 3, LUA_TBOOLEAN);
        set_option("lsp_auto_enable", lua_toboolean(L, 3) ? "true" : "false");
        return 0;
    }
    lua_rawset(L, 1);
    return 0;
}

int l_lsp(lua_State* L) {
    size_t n = 0;
    const char* name = luaL_checklstring(L, 1, &n);
    if(!lua_isnoneornil(L, 2)) luaL_checktype(L, 2, LUA_TTABLE);
    bool ok = true;
    {
        Json opts = Json::obj();
        std::string err;
        if(!lua_isnoneornil(L, 2)) lua_to_json(L, 2, opts, err);
        if(err.empty())
            err = lsp_configure(std::string_view(name, n), std::move(opts));
        if(!err.empty()) {
            err = std::format("winter.lsp(\"{}\"): {}", name, err);
            luaL_where(L, 1);
            lua_pushlstring(L, err.data(), err.size());
            lua_concat(L, 2);
            ok = false;
        }
    }
    return ok ? 0 : lua_error(L);
}

int l_lsp_goto(lua_State* L) {
    NavKind kind{};
    if(!nav_kind_from_name(luaL_checkstring(L, 1), kind))
        return luaL_argerror(
            L,
            1,
            "definition|declaration|type_definition|implementation|references");
    lsp_goto(kind);
    return 0;
}

int l_lsp_switch(lua_State*) {
    lsp_switch_source_header();
    return 0;
}

int l_lsp_code_action(lua_State* L) {
    lsp_code_action();
    return 0;
}

int l_jump_older(lua_State* L) {
    jump_older(static_cast<int>(luaL_optinteger(L, 1, 1)));
    return 0;
}

int l_jump_newer(lua_State* L) {
    jump_newer(static_cast<int>(luaL_optinteger(L, 1, 1)));
    return 0;
}

#include "script_deco.inc"

bool color_at(lua_State* L, int idx, uint32_t* out) {
    if(lua_isinteger(L, idx)) {
        *out = static_cast<uint32_t>(lua_tointeger(L, idx)) & 0xFFFFFF;
        return true;
    }
    if(lua_type(L, idx) != LUA_TSTRING) return false;
    const char* s = lua_tostring(L, idx);
    if(s[0] != '#' || std::strlen(s) != 7) return false;
    char* end = nullptr;
    const unsigned long v = std::strtoul(s + 1, &end, 16);
    if(*end != '\0') return false;
    *out = static_cast<uint32_t>(v);
    return true;
}

// winter.theme.set(group, {fg=, bg=, ul=, bold=, italic=, ...})
// winter.theme.set(group, false)  -- remove the override, back to the default
int l_theme_set(lua_State* L) {
    size_t n;
    const char* g = luaL_checklstring(L, 1, &n);
    const std::string_view group(g, n);
    if(lua_isnoneornil(L, 2) || (lua_isboolean(L, 2) && !lua_toboolean(L, 2))) {
        theme_unset(group);
        return 0;
    }
    const int t = lua_table_arg(L, 2);
    bool bad = false;
    const Style st = read_style(L, t, &bad);
    if(bad)
        return luaL_error(
            L, "winter.theme.set: colours are 0xRRGGBB or \"#rrggbb\"");
    theme_set(group, st);
    return 0;
}

// winter.theme.apply({ ["function"] = {...}, ["ui.statusline"] = {...} })
int l_theme_apply(lua_State* L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    lua_pushnil(L);
    while(lua_next(L, 1)) {
        if(lua_type(L, -2) != LUA_TSTRING)
            return luaL_error(L, "winter.theme.apply: keys are group names");
        size_t n;
        const char* g = lua_tolstring(L, -2, &n);
        const std::string_view group(g, n);
        if(lua_istable(L, -1)) {
            bool bad = false;
            const Style st = read_style(L, lua_gettop(L), &bad);
            if(bad)
                return luaL_error(
                    L, "winter.theme.apply: bad colour in '%s'", g);
            theme_set(group, st);
        } else if(lua_isboolean(L, -1) && !lua_toboolean(L, -1)) {
            theme_unset(group);
        } else {
            return luaL_error(
                L, "winter.theme.apply: '%s' needs a table or false", g);
        }
        lua_pop(L, 1);
    }
    return 0;
}

void push_color_field(lua_State* L, const char* key, uint32_t c) {
    if(c == 0xFFFFFFFF) return;
    char b[8];
    std::snprintf(b, sizeof b, "#%06x", c & 0xFFFFFF);
    lua_pushstring(L, b);
    lua_setfield(L, -2, key);
}

void push_flag_field(lua_State* L, const char* key, bool on) {
    if(!on) return;
    lua_pushboolean(L, 1);
    lua_setfield(L, -2, key);
}

// winter.theme.get(group) -> the override table, or nil if none is set
int l_theme_get(lua_State* L) {
    const auto st = theme_override(luaL_checkstring(L, 1));
    if(!st) {
        lua_pushnil(L);
        return 1;
    }
    lua_newtable(L);
    push_color_field(L, "fg", st->fg);
    push_color_field(L, "bg", st->bg);
    push_color_field(L, "ul", st->ul);
    push_flag_field(L, "bold", st->attrs & ATTR_BOLD);
    push_flag_field(L, "dim", st->attrs & ATTR_DIM);
    push_flag_field(L, "italic", st->attrs & ATTR_ITALIC);
    push_flag_field(L, "underline", st->attrs & ATTR_UNDERLINE);
    push_flag_field(L, "undercurl", st->attrs & ATTR_UNDERCURL);
    push_flag_field(L, "reverse", st->attrs & ATTR_REVERSE);
    push_flag_field(L, "strikethrough", st->attrs & ATTR_STRIKE);
    return 1;
}

// winter.theme.reset(): drop every override and the rainbow palette
int l_theme_reset(lua_State*) {
    theme_clear();
    return 0;
}

// winter.theme.rainbow({"#f38ba8", 0xfab387, ...}); no argument = built-in
int l_theme_rainbow(lua_State* L) {
    if(lua_isnoneornil(L, 1)) {
        theme_set_rainbow({});
        return 0;
    }
    luaL_checktype(L, 1, LUA_TTABLE);
    const lua_Integer n = luaL_len(L, 1);
    uint32_t c = 0;
    for(lua_Integer i = 1; i <= n; ++i) {  // validate first: nothing to unwind
        lua_rawgeti(L, 1, i);
        const bool ok = color_at(L, -1, &c);
        lua_pop(L, 1);
        if(!ok)
            return luaL_error(L,
                              "winter.theme.rainbow: item %d is not a colour",
                              static_cast<int>(i));
    }
    std::vector<uint32_t> v;
    for(lua_Integer i = 1; i <= n; ++i) {
        lua_rawgeti(L, 1, i);
        color_at(L, -1, &c);
        lua_pop(L, 1);
        v.push_back(c);
    }
    theme_set_rainbow(std::move(v));
    return 0;
}

// winter.theme.groups() -> the built-in ui.* / diag.* group names
int l_theme_groups(lua_State* L) {
    lua_newtable(L);
    lua_Integer i = 1;
    for(const std::string_view g : theme_ui_groups()) {
        lua_pushlstring(L, g.data(), g.size());
        lua_rawseti(L, -2, i++);
    }
    return 1;
}

int l_theme_link(lua_State* L) {
    size_t n, m;
    const char* a = luaL_checklstring(L, 1, &n);
    if(lua_isnoneornil(L, 2) || (lua_isboolean(L, 2) && !lua_toboolean(L, 2))) {
        theme_unlink({a, n});
        return 0;
    }
    const char* b = luaL_checklstring(L, 2, &m);
    theme_link({a, n}, {b, m});
    return 0;
}

// winter.fold.setup{ providers = {"treesitter","indent"},
//                    open = {"search","jump","undo","insert","quickfix","lsp"},
//                    minlines = 1, levelstart = -1 }
int l_fold_setup(lua_State* L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    FoldConfig& c = fold_config();
    lua_getfield(L, 1, "providers");
    if(lua_istable(L, -1)) {
        std::vector<std::string> v;
        for(lua_Integer i = 1;; ++i) {
            lua_rawgeti(L, -1, i);
            if(lua_isnil(L, -1)) {
                lua_pop(L, 1);
                break;
            }
            const std::string n = luaL_checkstring(L, -1);
            if(n != "treesitter" && n != "indent")
                return luaL_error(
                    L, "winter.fold.setup: unknown provider '%s'", n.c_str());
            v.push_back(n);
            lua_pop(L, 1);
        }
        c.providers = std::move(v);
    }
    lua_pop(L, 1);
    lua_getfield(L, 1, "open");
    if(lua_istable(L, -1)) {
        unsigned m = 0;
        for(lua_Integer i = 1;; ++i) {
            lua_rawgeti(L, -1, i);
            if(lua_isnil(L, -1)) {
                lua_pop(L, 1);
                break;
            }
            const std::string n = luaL_checkstring(L, -1);
            if(n == "search") m |= kFoldSearch;
            else if(n == "jump") m |= kFoldJump;
            else if(n == "undo") m |= kFoldUndo;
            else if(n == "insert") m |= kFoldInsert;
            else if(n == "quickfix") m |= kFoldQuickfix;
            else if(n == "lsp") m |= kFoldLsp;
            else
                return luaL_error(
                    L, "winter.fold.setup: unknown foldopen '%s'", n.c_str());
            lua_pop(L, 1);
        }
        c.open = m;
    }
    lua_pop(L, 1);
    lua_getfield(L, 1, "minlines");
    if(lua_isnumber(L, -1))
        c.minlines = std::max(1, static_cast<int>(lua_tointeger(L, -1)));
    lua_pop(L, 1);
    lua_getfield(L, 1, "levelstart");
    if(lua_isnumber(L, -1))
        c.levelstart = static_cast<int>(lua_tointeger(L, -1));
    lua_pop(L, 1);
    for(auto& b : E.buffers)
        b->folds.stale = true;  // providers may have changed
    return 0;
}

#include "script_ui.inc"

struct PluginInfo {
    std::string name, path;
    std::string error{};  // set when plugin.lua failed to load or run
    bool started = false;
};
std::vector<PluginInfo> g_plugins;  // rebuilt by every (re)load, sorted by name
std::set<std::string> g_plugin_off;  // winter.plugin.disable() from init.lua

std::vector<PluginInfo> scan_plugins(const std::string& dir) {
    namespace fs = std::filesystem;
    std::vector<PluginInfo> out;
    std::error_code ec;
    for(fs::directory_iterator it(fs::path(dir) / "plugins", ec), end;
        !ec && it != end;
        it.increment(ec)) {
        const std::string n = it->path().filename().string();
        if(n.empty() || n[0] == '.' || n[0] == '_' || !it->is_directory(ec))
            continue;
        out.push_back({.name = n, .path = it->path().string()});
    }
    std::ranges::sort(out, {}, &PluginInfo::name);
    return out;
}

void start_plugins() {
    namespace fs = std::filesystem;
    for(PluginInfo& p : g_plugins) {
        if(g_plugin_off.contains(p.name)) continue;
        const std::string entry = p.path + "/plugin.lua";
        std::error_code ec;
        if(!fs::is_regular_file(entry, ec)) continue;  // library-only plugin
        if(luaL_loadfile(g_L, entry.c_str()) != LUA_OK) {
            p.error = lua_tostring(g_L, -1);
            report(p.error.c_str());
            lua_pop(g_L, 1);
            continue;  // a broken plugin must not stop the rest
        }
        lua_pushlstring(g_L, p.name.data(), p.name.size());  // plugin.lua: ...
        lua_pushlstring(g_L, p.path.data(), p.path.size());
        if(call(2)) p.started = true;
        else p.error = g_last_error;
    }
}

int l_plugin_list(lua_State* L) {
    lua_createtable(L, static_cast<int>(g_plugins.size()), 0);
    lua_Integer i = 1;
    for(const PluginInfo& p : g_plugins) {
        lua_createtable(L, 0, 5);
        lua_pushlstring(L, p.name.data(), p.name.size());
        lua_setfield(L, -2, "name");
        lua_pushlstring(L, p.path.data(), p.path.size());
        lua_setfield(L, -2, "path");
        lua_pushboolean(L, p.started);
        lua_setfield(L, -2, "started");
        lua_pushboolean(L, g_plugin_off.contains(p.name));
        lua_setfield(L, -2, "disabled");
        if(!p.error.empty()) {
            lua_pushlstring(L, p.error.data(), p.error.size());
            lua_setfield(L, -2, "error");
        }
        lua_rawseti(L, -2, i++);
    }
    return 1;
}

int l_plugin_disable(lua_State* L) {
    for(int i = 1, n = lua_gettop(L); i <= n; ++i)
        g_plugin_off.insert(luaL_checkstring(L, i));
    return 0;
}

const luaL_Reg kPlugin[] = {
    {"list",    l_plugin_list   },
    {"disable", l_plugin_disable},
    {nullptr,   nullptr         }
};

const luaL_Reg kBuf[] = {
    {"replace", l_replace},
    {nullptr,   nullptr  }
};
const luaL_Reg kUi[] = {
    {"input",  l_input },
    {"status", l_status},
    {nullptr,  nullptr }
};
const luaL_Reg kFloat[] = {
    {"open",   l_float       },
    {"put",    l_float_put   },
    {"clear",  l_float_clear },
    {"close",  l_float_close },
    {"cursor", l_float_cursor},
    {nullptr,  nullptr       }
};
const luaL_Reg kDeco[] = {
    {"ns",    l_ns      },
    {"span",  l_span    },
    {"eol",   l_eol     },
    {"clear", l_clear_ns},
    {nullptr, nullptr   }
};
const luaL_Reg kLsp[] = {
    {"setup",                l_lsp            },
    {"goto",                 l_lsp_goto       },
    {"switch_source_header", l_lsp_switch     },
    {"code_action",          l_lsp_code_action},
    {nullptr,                nullptr          }
};
const luaL_Reg kFold[] = {
    {"setup", l_fold_setup},
    {nullptr, nullptr     }
};
const luaL_Reg kJump[] = {
    {"older", l_jump_older},
    {"newer", l_jump_newer},
    {nullptr, nullptr     }
};
const luaL_Reg kSnippet[] = {
    {"expand", l_snippet    },
    {"add",    l_snippet_add},
    {nullptr,  nullptr      }
};
const luaL_Reg kLang[] = {
    {"comment", l_comment},
    {nullptr,   nullptr  }
};
const luaL_Reg kTheme[] = {
    {"set",     l_theme_set    },
    {"apply",   l_theme_apply  },
    {"get",     l_theme_get    },
    {"reset",   l_theme_reset  },
    {"rainbow", l_theme_rainbow},
    {"groups",  l_theme_groups },
    {"link",    l_theme_link   },
    {nullptr,   nullptr        }
};

}  // namespace

lua_State* script_state() { return g_L; }

bool script_call(int nargs, int nresults) { return call(nargs, nresults); }

void script_register(const char* group, const luaL_Reg* funcs) {
    const int base = lua_gettop(g_L);
    lua_getglobal(g_L, "winter");
    if(group) {
        lua_getfield(g_L, -1, group);
        if(!lua_istable(g_L, -1)) {
            lua_pop(g_L, 1);
            lua_newtable(g_L);
            lua_pushvalue(g_L, -1);
            lua_setfield(g_L, -3, group);
        }
    }
    luaL_setfuncs(g_L, funcs, 0);
    lua_settop(g_L, base);
}

bool script_init() {
    g_L = luaL_newstate();
    if(!g_L) return false;
    luaL_openlibs(g_L);
    prepend_package_path(WINTER_CONFDIR "/themes");
    lua_newtable(g_L);  // winter
    set_opt_table("opt", opt_index, opt_newindex);
    set_opt_table("opt_local", optl_index, optl_newindex);
    lua_pushstring(g_L, WINTER_VERSION);
    lua_setfield(g_L, -2, "version");
    lua_setglobal(g_L, "winter");

    script_register("buf", kBuf);
    script_register("ui", kUi);
    script_register("float", kFloat);
    script_register("deco", kDeco);
    script_register("lsp", kLsp);
    lua_getglobal(g_L, "winter");
    lua_getfield(g_L, -1, "lsp");
    lua_newtable(g_L);
    lua_pushcfunction(g_L, lsp_index);
    lua_setfield(g_L, -2, "__index");
    lua_pushcfunction(g_L, lsp_newindex);
    lua_setfield(g_L, -2, "__newindex");
    lua_setmetatable(g_L, -2);
    lua_pop(g_L, 2);  // winter.lsp and winter
    script_register("plugin", kPlugin);
    script_register("jump", kJump);
    script_register("fold", kFold);
    script_register("snippet", kSnippet);
    script_register("lang", kLang);
    script_register("theme", kTheme);
    script_register("tree", kTreeLua);
    script_register("statusline", kStatusline);
    script_register("buf", kBufExt);
    script_register("win", kWin);
    script_register("job", kJob);
    script_register("timer", kTimer);
    script_register("picker", kPicker);
    script_register("ui", kUiExt);
    script_register("diag", kDiag);
    script_register("options", kOptions);
    script_register("lsp", kLspExt);
    script_open_buf();
    script_open_ext();
    script_open_fs();
    script_open_api();
    script_open_json();
    script_open_reg();
    script_open_mark();
    script_open_keys();
    script_open_win();
    script_open_ts();
    ts_install_provider();
    script_open_runtime();  // last: it builds on every group above

    lua_pushcfunction(g_L, l_print);
    lua_setglobal(g_L, "print");
    return true;
}

void script_shutdown() {
    if(g_L) lua_close(g_L);
    g_L = nullptr;
}

std::string script_config_dir() {
    namespace fs = std::filesystem;
    if(const char* x = std::getenv("XDG_CONFIG_HOME"); x && *x)
        return (fs::path(x) / "winter").string();
    if(const char* h = std::getenv("HOME"); h && *h)
        return (fs::path(h) / ".config" / "winter").string();
    return {};
}

namespace {

// ---- config reload ---------------------------------------------------------

bool g_snapped = false;
Options g_opts0;          // options as they were before the config
std::string g_base_path;  // package.path before we touched it
std::set<std::string> g_stock_globals;  // _G / package.loaded before the config
std::set<std::string> g_stock_modules;
std::vector<WatchId> g_cfg_watches;
TimerId g_cfg_timer = 0;
bool g_reloading = false;

// the string keys of the table at stack index idx
std::set<std::string> keys_of(int idx) {
    std::set<std::string> out;
    idx = lua_absindex(g_L, idx);
    lua_pushnil(g_L);
    while(lua_next(g_L, idx)) {
        if(lua_type(g_L, -2) == LUA_TSTRING) out.insert(lua_tostring(g_L, -2));
        lua_pop(g_L, 1);
    }
    return out;
}

// nil every string key of the table at idx that isn't in `keep`
void forget_new_keys(int idx, const std::set<std::string>& keep) {
    idx = lua_absindex(g_L, idx);
    std::vector<std::string> drop;
    for(const std::string& k : keys_of(idx))
        if(!keep.contains(k)) drop.push_back(k);
    for(const std::string& k : drop) {
        lua_pushnil(g_L);
        lua_setfield(g_L, idx, k.c_str());
    }
}

// first call only: remember what "no config" looks like
void snapshot_builtins() {
    if(g_snapped) return;
    g_snapped = true;
    registry_snapshot();
    g_opts0 = opts;
    lua_pushglobaltable(g_L);
    g_stock_globals = keys_of(-1);
    lua_pop(g_L, 1);
    lua_getglobal(g_L, "package");
    lua_getfield(g_L, -1, "path");
    g_base_path = lua_tostring(g_L, -1);
    lua_pop(g_L, 1);
    lua_getfield(g_L, -1, "loaded");
    g_stock_modules = keys_of(-1);
    lua_pop(g_L, 2);
}

// put everything the config could have set back to the built-in state
void reset_config_state() {
    script_ext_reset();  // keymaps, actions, operators, commands, Lua handlers
    for(auto& [id, t] : g_timers)
        if(t->cur) loop_cancel(t->cur);
    g_timers.clear();
    statusline_reset();
    g_sl_anon[0].clear();
    g_sl_anon[1].clear();
    theme_clear();
    snippet_clear();
    opts = g_opts0;
    for(const auto& b : E.buffers) b->bo = {};  // re-applied by file_type below
    set_cursor_for_mode(E.mode);
    normal_reset();  // a half-typed chord may point at a mapping that is gone

    lua_pushglobaltable(g_L);
    forget_new_keys(-1, g_stock_globals);
    lua_pop(g_L, 1);
    lua_getglobal(g_L, "package");  // so require() re-reads the files
    lua_getfield(g_L, -1, "loaded");
    forget_new_keys(-1, g_stock_modules);
    lua_pop(g_L, 2);
    lua_gc(g_L, LUA_GCCOLLECT, 0);
}

// every .lua under the config dir must at least compile, else the reload is
// refused and the running config stays
bool config_compiles(const std::string& dir) {
    namespace fs = std::filesystem;
    std::error_code ec;
    fs::recursive_directory_iterator it(
        dir, fs::directory_options::skip_permission_denied, ec);
    for(const fs::recursive_directory_iterator end; !ec && it != end;
        it.increment(ec)) {
        if(!it->is_regular_file(ec) || it->path().extension() != ".lua")
            continue;
        if(luaL_loadfile(g_L, it->path().c_str()) != LUA_OK) {
            report(lua_tostring(g_L, -1));
            lua_pop(g_L, 1);
            editor_set_status_message(
                "Reload aborted, config unchanged: {}",
                g_last_error.substr(0, g_last_error.find('\n')));
            return false;
        }
        lua_pop(g_L, 1);
    }
    return true;
}

bool run_init(const std::string& dir) {
    namespace fs = std::filesystem;
    const std::string init = (fs::path(dir) / "init.lua").string();
    std::error_code ec;
    if(!fs::exists(init, ec)) return false;

    // rebuilt from the original each time so reloads don't stack prefixes
    g_plugins = scan_plugins(dir);
    g_plugin_off.clear();
    const std::string path = std::format(
        "{0}/?.lua;{0}/?/init.lua;{0}/plugins/?.lua;{0}/plugins/?/init.lua;{1}",
        dir,
        g_base_path);
    lua_getglobal(g_L, "package");
    lua_pushstring(g_L, path.c_str());
    lua_setfield(g_L, -2, "path");
    lua_pop(g_L, 1);
    if(luaL_loadfile(g_L, init.c_str()) != LUA_OK) {
        report(lua_tostring(g_L, -1));
        lua_pop(g_L, 1);
        return false;
    }
    const bool ok = call(0);
    if(ok) start_plugins();
    return ok;
}

// debounce: one save usually fires several inotify events
void schedule_reload() {
    if(!opts.hot_reload) return;
    if(g_cfg_timer) loop_cancel(g_cfg_timer);
    g_cfg_timer = loop_after(150, [] {
        g_cfg_timer = 0;
        script_reload();
    });
}

// watch the config dir and every directory below it; rebuilt after a reload
// so new sub-directories get picked up
void watch_config_tree() {
    namespace fs = std::filesystem;
    for(const WatchId id : g_cfg_watches) watch_remove(id);
    g_cfg_watches.clear();
    const std::string dir = script_config_dir();
    std::error_code ec;
    if(dir.empty() || !fs::is_directory(dir, ec)) return;

    const auto on_event = [](const std::string& name, unsigned) {
        if(name.ends_with(".lua"))
            schedule_reload();  // not swap files, 4913...
    };
    const auto add = [&](const fs::path& p) {
        if(const WatchId id = watch_dir(p.string(), on_event))
            g_cfg_watches.push_back(id);
    };
    add(dir);
    fs::recursive_directory_iterator it(
        dir, fs::directory_options::skip_permission_denied, ec);
    for(const fs::recursive_directory_iterator end; !ec && it != end;
        it.increment(ec))
        if(it->is_directory(ec)) add(it->path());
}

}  // namespace

void script_load_config() {
    if(!g_L) return;
    snapshot_builtins();
    const std::string dir = script_config_dir();
    if(dir.empty()) return;
    run_init(dir);
    watch_config_tree();
}

bool script_source(std::string_view path) {
    if(!g_L) return false;
    const std::string p(path);
    if(luaL_loadfile(g_L, p.c_str()) != LUA_OK) {
        report(lua_tostring(g_L, -1));
        lua_pop(g_L, 1);
        return false;
    }
    return call(0);
}

bool script_reload() {
    if(!g_L || g_reloading) return false;
    if(g_call_depth > 0) {  // inside a Lua callback: try again once it returned
        loop_after(100, [] { script_reload(); });
        return false;
    }
    const std::string dir = script_config_dir();
    std::error_code ec;
    if(dir.empty() || !std::filesystem::exists(dir + "/init.lua", ec)) {
        editor_set_status_message("Reload: no init.lua in {}", dir);
        return false;
    }
    snapshot_builtins();
    if(!config_compiles(dir)) return false;

    g_reloading = true;
    reset_config_state();
    g_last_error.clear();
    run_init(dir);
    watch_config_tree();
    g_reloading = false;
    if(g_last_error.empty()) editor_set_status_message("Config reloaded");
    for(const auto& b :
        E.buffers) {  // open buffers get their file_type handlers again
        if(b->syntax.lang().empty()) continue;
        EventBufScope scope(b.get());
        events_emit("file_type", {b->filename, std::string(b->syntax.lang())});
    }
    events_emit("reload");  // handlers from the new config see this one
    return g_last_error.empty();
}

void script_reload_later() {
    loop_post([] { script_reload(); });
}

std::string script_eval(std::string_view code) {
    if(!g_L) return "Lua is not available";
    const std::string expr = "return " + std::string(code);
    int rc = luaL_loadbuffer(g_L, expr.data(), expr.size(), "=:lua");
    if(rc != LUA_OK) {
        lua_pop(g_L, 1);
        rc = luaL_loadbuffer(g_L, code.data(), code.size(), "=:lua");
    }
    if(rc != LUA_OK) {
        report(lua_tostring(g_L, -1));
        lua_pop(g_L, 1);
        return "";
    }
    const int before = lua_gettop(g_L) - 1;
    if(!call(0, LUA_MULTRET)) return "";
    lua_pushcfunction(g_L, join_values);
    lua_insert(g_L, before + 1);
    if(!call(lua_gettop(g_L) - (before + 1), 1)) {
        lua_settop(g_L, before);
        return "";
    }
    std::string out = lua_tostring(g_L, -1);
    lua_settop(g_L, before);
    return out;
}

const std::string& script_last_error() { return g_last_error; }
