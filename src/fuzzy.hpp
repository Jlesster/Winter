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

#include <cstddef>
#include <string_view>
#include <vector>

namespace fuzzy {
int rank(std::string_view f, std::string_view q);

// True when byte i of f starts a word (after a non-alnum, or a camelCase hump).
bool word_start(std::string_view f, size_t i);

struct Match {
    int score = 0;
    std::vector<size_t> pos;
};

bool match(std::string_view text, std::string_view q, Match& out);


// Path scoring: space-separated terms are ANDed. Each term matches the
// basename first (bonus), else the whole path. Higher is better; out.pos are
// highlight offsets into `path`.
bool path_match(std::string_view path, std::string_view q, Match& out);

}  // namespace fuzzy
