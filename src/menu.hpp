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
#include <functional>
#include <string>
#include <vector>

#include "overlay.hpp"

struct MenuItem {
    std::string label;
    std::string detail;
    char kind = 0;
    bool disabled = false;
    std::vector<size_t> hl;
    size_t id = 0;
    std::string icon;               // drawn before the label (e.g. a devicon)
    uint32_t icon_fg = 0xFFFFFFFF;  // unset = same as the label
    size_t dim_to = 0;  // label bytes [0, dim_to) drawn dimmed (dir part)
    bool header = false;
};

struct MenuSpec {
    OverlaySpec::At at = OverlaySpec::At::Screen;
    int x = 0, y = 0;
    bool up = false;
    bool framed = false;
    bool cover_bars = false;
    bool in_prompt = false;
    int z = 60;
    int max_rows = 8;
    int min_w = 20;
    int max_w = 80;
    // Size the detail column to the widest detail (up to max_w) instead of
    // a third of max_w, so no description is cut while the width stays minimal.
    bool fit_detail = false;
    std::function<bool(int)> on_key;
    bool modal = false;
    bool fixed = false;
    Style border_style{};
};

class Menu {
public:
    Menu() = default;
    Menu(const Menu&) = delete;
    Menu& operator=(const Menu&) = delete;

    void open(const MenuSpec& spec);
    void close();
    bool is_open() const { return want_; }
    bool visible() const { return id_ != 0; }

    void set_items(std::vector<MenuItem> items);
    bool move(int delta);
    void select(size_t i);
    void set_footer(std::string s) { footer_ = std::move(s); }

    size_t size() const { return items_.size(); }
    const MenuItem* selected() const;
    const MenuItem& at(size_t i) const { return items_[i]; }

private:
    void layout();
    void paint(OverlayId id);

    MenuSpec spec_;
    std::vector<MenuItem> items_;
    size_t sel_ = 0, top_ = 0;
    OverlayId id_ = 0;
    unsigned gen_ = 0;
    bool want_ = false;
    std::string footer_;
    int off_ = 0, lw_ = 0, dw_ = 0, inner_ = 0, rows_ = 0, icon_w_ = 0;
    bool kinds_ = false;
};
