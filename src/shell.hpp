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

struct ShellResult {
    std::string out;
    int code = 0;
    bool ok = true;
};
ShellResult shell_run(const std::string& cmd, const std::string* input);

// Hands a web or mail link (http://, https://, mailto:) to the desktop's
// default handler, detached. False if it isn't such a link or can't be run.
bool open_url(const std::string& url);
