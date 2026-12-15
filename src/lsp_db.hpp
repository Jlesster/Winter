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
#include "json.hpp"

// The server database: a prebuilt lspdb.json (nvim-lspconfig server definitions
// joined with mason-registry install recipes) published by
// github.com/Jlesster/Winter-LSPDB. lsp_db_refresh keeps a shallow clone of it
// under <data>/lsp/src and copies the file to <data>/lsp/lspdb.json, the only
// thing winter reads at run time.
//
// A server entry: cmd, filetypes (nvim names plus the grammar name where it
// differs), root_markers (array of arrays, see lsp_root.hpp),
// workspace_required, root_dir_fn (markers were recovered from a root_dir
// function: approximate), settings, init_options, package (key into
// "packages").

std::string lsp_db_dir();  // <data>/lsp

// The entry for a server, or a null Json when unknown (or no database yet).
const Json& lsp_db_server(std::string_view name);
std::vector<std::string> lsp_db_names();
// A package's install recipe (key into "packages"), or a null Json.
const Json& lsp_db_package(std::string_view name);
// The package behind a server name or a package name; "" when neither is known.
std::string lsp_db_package_of(std::string_view name);
// Servers whose filetypes include `lang`, sorted.
std::vector<std::string> lsp_db_servers_for(std::string_view lang);

std::vector<std::string> lsp_db_package_names();

// git clone / fetch Winter-LSPDB, validate lspdb.json and swap it in.
// done(ok, msg) may be empty.
void lsp_db_refresh(std::function<void(bool, std::string)> done);
// lsp_db_refresh when the database is missing or more than a week old.
void lsp_db_autorefresh();

// Human-readable entry for :lsp info.
std::string lsp_db_describe(std::string_view name);
