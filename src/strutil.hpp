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

// Small shared helpers that used to be copy-pasted per translation unit.
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <system_error>

#include <unistd.h>

namespace strutil {

// POSIX single-quote for embedding in a /bin/sh command line.
inline std::string sh_quote(std::string_view s) {
    std::string o = "'";
    for(const char c : s) {
        if(c == '\'') o += "'\\''";
        else o += c;
    }
    o += '\'';
    return o;
}

// Whole file into `out` (replacing it). False only if it cannot be opened.
// Reads in 64 KiB blocks, so files that report size 0 (procfs) still work.
inline bool read_file(const std::filesystem::path& p, std::string& out) {
    std::ifstream in(p, std::ios::binary);
    if(!in) return false;
    out.clear();
    std::error_code ec;
    const auto n = std::filesystem::file_size(p, ec);
    if(!ec) out.reserve(static_cast<size_t>(n));
    char buf[1 << 16];
    while(in.read(buf, sizeof buf) || in.gcount() > 0)
        out.append(buf, static_cast<size_t>(in.gcount()));
    return true;
}

// Same, returning the contents ("" when unreadable).
inline std::string read_file(const std::filesystem::path& p) {
    std::string s;
    read_file(p, s);
    return s;
}

// ASCII-only lower-casing; bytes >= 0x80 pass through untouched.
inline std::string lower(std::string_view s) {
    std::string o(s);
    for(char& c : o)
        if(c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return o;
}

// Strip leading/trailing whitespace (isspace set). View into `s`.
inline std::string_view trim(std::string_view s) {
    const auto ws = [](char c) { return c == ' ' || (c >= '\t' && c <= '\r'); };
    while(!s.empty() && ws(s.front())) s.remove_prefix(1);
    while(!s.empty() && ws(s.back())) s.remove_suffix(1);
    return s;
}

// Last line of `s`, ignoring trailing whitespace/newlines.
inline std::string last_line(std::string_view s) {
    while(!s.empty() &&
          (s.back() == ' ' || (s.back() >= '\t' && s.back() <= '\r')))
        s.remove_suffix(1);
    const size_t nl = s.rfind('\n');
    return std::string(nl == std::string_view::npos ? s : s.substr(nl + 1));
}

// Append code point `c` to `o` as UTF-8.
inline void put_utf8(std::string& o, uint32_t c) {
    if(c < 0x80) {
        o += static_cast<char>(c);
    } else if(c < 0x800) {
        o += static_cast<char>(0xC0 | (c >> 6));
        o += static_cast<char>(0x80 | (c & 0x3F));
    } else if(c < 0x10000) {
        o += static_cast<char>(0xE0 | (c >> 12));
        o += static_cast<char>(0x80 | ((c >> 6) & 0x3F));
        o += static_cast<char>(0x80 | (c & 0x3F));
    } else {
        o += static_cast<char>(0xF0 | (c >> 18));
        o += static_cast<char>(0x80 | ((c >> 12) & 0x3F));
        o += static_cast<char>(0x80 | ((c >> 6) & 0x3F));
        o += static_cast<char>(0x80 | (c & 0x3F));
    }
}

// Is `prog` runnable: a path with '/' is tested directly, else searched on
// $PATH.
inline bool have_exe(std::string_view prog) {
    const std::string p(prog);
    if(p.find('/') != std::string::npos) return access(p.c_str(), X_OK) == 0;
    const char* path = std::getenv("PATH");
    if(!path) return false;
    std::string_view rest = path;
    while(true) {
        const size_t c = rest.find(':');
        const std::string dir(rest.substr(0, c));
        if(!dir.empty() && access((dir + "/" + p).c_str(), X_OK) == 0)
            return true;
        if(c == std::string_view::npos) return false;
        rest.remove_prefix(c + 1);
    }
}

}  // namespace strutil
