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
#include <string>
#include <vector>
#include "json.hpp"

// Turns a package of the server database (a mason-registry recipe, see
// lsp_db.hpp) into a shell script plus the executables it should leave behind.
// Pure: nothing here touches the disk or the network, so every recipe can be
// checked without installing anything.

struct Platform {
    std::string os = "linux";  // linux, darwin
    std::string arch = "x64";  // x64, arm64, x86, armv7
    bool musl = false;
};
Platform lsp_platform();  // this machine

// Registry targets this platform accepts, best first:
// linux_x64_gnu, linux_x64, linux, unix
std::vector<std::string> lsp_targets(const Platform& pf);

struct BinLink {
    std::string name;    // what it is called in <data>/lsp/bin
    std::string path;    // relative to the package directory
    std::string runner;  // "" when the file runs itself; else "node", "java -jar"...
};

struct InstallPlan {
    std::string error;               // why this package can't be installed here
    std::string script;              // POSIX sh, to run inside the empty package dir
    std::vector<std::string> tools;  // programs the script needs: curl, npm, ...
    std::vector<BinLink> bins;
};

// Backends: github release assets, npm, pypi, cargo, golang. The rest of the
// registry (build-from-source recipes, gem, nuget, ...) gets an error saying so.
InstallPlan lsp_plan(const Json& pkg, const Platform& pf);
