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

#include "lsp_root.hpp"
#include <filesystem>
#include <system_error>
#include <vector>

namespace {
namespace fs = std::filesystem;

bool glob(std::string_view pat, std::string_view s) {
    const size_t star = pat.find('*');
    if(star == std::string_view::npos) return pat == s;
    const std::string_view head = pat.substr(0, star), tail = pat.substr(star + 1);
    if(s.size() < head.size() + tail.size()) return false;
    if(!s.starts_with(head)) return false;
    // one "*" per marker is all the data uses; more match as one run
    return tail.find('*') == std::string_view::npos
               ? s.ends_with(tail)
               : glob(tail, s.substr(head.size()));
}

bool has_marker(const fs::path& dir, const std::string& m) {
    std::error_code ec;
    if(m.find('*') == std::string::npos) return fs::exists(dir / m, ec);
    for(const auto& e : fs::directory_iterator(dir, ec))
        if(glob(m, e.path().filename().string())) return true;
    return false;
}

// "a" -> [[a]]; ["a", ["b", "c"]] -> [[a], [b, c]]
std::vector<std::vector<std::string>> groups_of(const Json& markers) {
    std::vector<std::vector<std::string>> out;
    if(markers.is_string()) {
        out.push_back({std::string(markers.as_str())});
        return out;
    }
    if(!markers.is_array()) return out;
    for(const Json& item : markers.items()) {
        std::vector<std::string> g;
        if(item.is_string()) g.emplace_back(item.as_str());
        else if(item.is_array())
            for(const Json& m : item.items())
                if(m.is_string()) g.emplace_back(m.as_str());
        if(!g.empty()) out.push_back(std::move(g));
    }
    return out;
}
}  // namespace

std::string lsp_find_root(const Json& cfg, std::string_view path) {
    if(cfg["root_dir"].is_string() && !cfg["root_dir"].as_str().empty())
        return std::string(cfg["root_dir"].as_str());
    std::error_code ec;
    const fs::path file = fs::absolute(fs::path(path), ec);
    if(ec) return {};
    for(const auto& group : groups_of(cfg["root_markers"])) {
        for(fs::path d = file.parent_path(); !d.empty(); d = d.parent_path()) {
            for(const std::string& m : group)
                if(has_marker(d, m)) return d.string();
            if(d == d.root_path()) break;
        }
    }
    return {};
}

std::optional<std::string> lsp_root_for(const Json& cfg, std::string_view path) {
    if(std::string r = lsp_find_root(cfg, path); !r.empty()) return r;
    if(cfg["workspace_required"].as_bool()) return std::nullopt;
    std::error_code ec;
    const fs::path file = fs::absolute(fs::path(path), ec);
    const fs::path cwd = fs::current_path(ec);
    if(!ec && !cwd.empty()) {
        const std::string c = cwd.string(), f = file.string();
        if(f.size() > c.size() && f.starts_with(c) &&
           (c.ends_with('/') || f[c.size()] == '/'))
            return c;
    }
    return file.parent_path().string();
}
