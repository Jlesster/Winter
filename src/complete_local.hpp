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
#include <string>
#include <vector>

struct Buffer;

// Built-in completion sources. A language server may know nothing about a
// file (mesonlsp answers every request in meson.options with an empty list) or
// there may be no server at all. These sources work from the buffer text alone;
// complete.cpp merges their items with whatever the server sent, dropping any
// whose label the server already offered.

struct LocalItem {
    std::string label;   // shown in the menu
    std::string filter;  // what the typed text is matched against
    std::string detail;
    std::string doc;   // markdown
    std::string text;  // inserted; a snippet body when `snippet`
    int kind = 0;      // LSP CompletionItemKind
    bool snippet = false;
};

// Some built-in source handles this buffer.
bool completion_local_applies(const Buffer& b);

// Items at the word that starts at `word_start` and ends at `cursor`.
// Empty when no source applies or nothing fits the position.
std::vector<LocalItem>
completion_local_items(const Buffer& b, size_t word_start, size_t cursor);

