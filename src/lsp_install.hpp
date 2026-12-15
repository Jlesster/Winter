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

#pragma once
#include <functional>
#include <string>
#include <string_view>
#include <vector>

// Language-server packages, winter's own Mason: recipes come from the server
// database (lsp_db.hpp), get planned by lsp_recipe.hpp, and land in
//   <data>/lsp/packages/<package>/   the files, plus a .winter.json receipt
//   <data>/lsp/bin/<name>            what a server's cmd[0] resolves to
// Nothing is installed system-wide and PATH is left alone.

std::string lsp_pkg_root();  // <data>/lsp/packages
std::string lsp_bin_dir();   // <data>/lsp/bin

// <bin>/<cmd0> when winter has installed it, else cmd0 unchanged (PATH
// decides).
std::string lsp_resolve_exe(std::string_view cmd0);
// cmd0 can be run: an existing path, or something in lsp_bin_dir() or on PATH.
bool lsp_exe_found(std::string_view cmd0);

bool lsp_installed(std::string_view package);
std::vector<std::string> lsp_installed_names();

using LspProgress = std::function<void(std::string_view line)>;
using LspDone = std::function<void(bool ok, std::string msg)>;

// `what` is a server (lua_ls) or a package (lua-language-server) name. The
// previous install stays in place until the new one has worked.
void lsp_install(std::string_view what, LspProgress progress, LspDone done);
// Reinstall what the registry has moved past. Empty `what`: every outdated
// package, one after another.
void lsp_update(std::string_view what, LspProgress progress, LspDone done);
std::string lsp_uninstall(std::string_view what);  // the message to show
void lsp_auto_enable();       // auto enable winter managed lsp's
std::string lsp_list_text();  // :lsp list

enum class PkgState {
    Available, Installed, Outdated, Installing, Failed, OnPath, Unsupported
};

struct LspRow {
    std::string server, package;
    PkgState state = PkgState::Available;
    std::string have, latest;
    std::string note;
    bool enabled = false;  // registered and not switched off
    std::vector<std::string> filetypes;
};

std::vector<LspRow> lsp_rows();
void lsp_on_change(std::function<void()> fn);

// Output of the last install of a package (also why it failed); "" if none.
std::string lsp_install_log(std::string_view package);
// Registers or switches off a server, and remembers that across runs.
std::string lsp_set_enabled(std::string_view server, bool on);
