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
#include <optional>
#include <string>
#include <string_view>
#include "json.hpp"

// The project root of `path` for a resolved server config:
//   "root_dir"      a fixed directory (set by the user), used as it is
//   "root_markers"  an array walked up from the file, each item tried in order
//                   against every ancestor: a name, or an array of names that
//                   tie. "*" globs a name ("*.sln").
// Empty when nothing matches.
std::string lsp_find_root(const Json& cfg, std::string_view path);

// Where to run the server for this file: the marker root; failing that, unless
// the config says "workspace_required", the cwd when the file is under it,
// else the file's own directory. nullopt: don't start it for this file.
std::optional<std::string> lsp_root_for(const Json& cfg, std::string_view path);
