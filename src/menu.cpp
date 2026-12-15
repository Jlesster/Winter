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

#include "menu.hpp"
#include "render.hpp"

#include <algorithm>
#include <utility>

#include "columns.hpp"
#include "editor.hpp"
#include "overlay.hpp"
#include "theme.hpp"
#include "tree.hpp"
#include "utf8.hpp"

namespace {

}  // namespace

void Menu::open(const MenuSpec& spec) {
    spec_ = spec;
    want_ = true;
    layout();
}

void Menu::close() {
    want_ = false;
    ++gen_;  // the overlay's on_close must not touch us any more
    const OverlayId old = std::exchange(id_, 0);
    if(old) overlay_close(old);
}

void Menu::set_items(std::vector<MenuItem> items) {
    items_ = std::move(items);
    sel_ = top_ = 0;
    for(size_t i = 0; i < items_.size(); ++i)
        if(!items_[i].disabled) {
            sel_ = i;
            break;
        }
    layout();
}

bool Menu::move(int delta) {
    const size_t n = items_.size();
    if(!n) return false;
    size_t i = sel_;
    for(size_t k = 0; k < n; ++k) {
        i = delta < 0 ? (i + n - 1) % n : (i + 1) % n;
        if(!items_[i].disabled) {
            sel_ = i;
            return true;
        }
    }
    return false;
}

void Menu::select(size_t i) {
    if(i < items_.size() && !items_[i].disabled) sel_ = i;
}

const MenuItem* Menu::selected() const {
    return sel_ < items_.size() ? &items_[sel_] : nullptr;
}

// (Re)creates the overlay at the size the current items need. Overlay cells
// are fixed at open time, so any change of size means close + open.
void Menu::layout() {
    const bool reuse = spec_.fixed && want_ && id_ != 0;
    unsigned gen = ++gen_;
    if(!reuse) {
        gen = ++gen_;
        if(const OverlayId old = std::exchange(id_, 0)) overlay_close(old);
    }
    if(!want_ || (items_.empty() && !spec_.fixed)) return;

    int lw = 0, dw = 0;
    kinds_ = false;
    icon_w_ = 0;
    for(const MenuItem& it : items_) {
        lw = std::max(lw, text_width(it.label));
        dw = std::max(dw, text_width(it.detail));
        icon_w_ = std::max(icon_w_, text_width(it.icon));
        kinds_ = kinds_ || it.kind != 0;
    }
    off_ = spec_.framed ? 1 : 0;
    const int screen_w = editor_screen_cols();
    const int cap = std::max(4, std::min(spec_.max_w, screen_w) - 2 * off_);
    const int kind_w = kinds_ ? 2 : 0;
    // fit_detail: the detail gets whatever room the widest label leaves
    const int dcap = spec_.fit_detail
                         ? std::max(0, cap - (kind_w + icon_w_ + lw + 4))
                         : cap / 3;
    dw_ = spec_.fixed ? (dw ? cap / 3 : 0) : std::min(dw, dcap);
    const int detail_w = dw_ ? 2 + dw_ : 0;
    inner_ = spec_.fixed ? cap
                         : std::clamp(1 + kind_w + icon_w_ + lw + detail_w + 1,
                                      std::min(spec_.min_w, cap),
                                      cap);
    lw_ = std::max(1, inner_ - 2 - kind_w - icon_w_ - detail_w);
    rows_ = spec_.fixed ? spec_.max_rows
                        : std::min<int>(spec_.max_rows,
                                        static_cast<int>(items_.size()));
    if(reuse) return;  // same overlay, the next paint shows the new items

    OverlaySpec o;
    o.at = spec_.at;
    o.x = spec_.x;
    o.w = inner_ + 2 * off_;
    o.h = rows_ + 2 * off_;
    o.y = (spec_.at == OverlaySpec::At::Screen && spec_.up) ? spec_.y - o.h
                                                            : spec_.y;
    o.z = spec_.z;
    o.framed = spec_.framed;
    o.border_style = spec_.border_style;
    o.cover_bars = spec_.cover_bars;
    o.show_in_prompt = spec_.in_prompt;
    o.on_key = spec_.on_key;
    o.modal = spec_.modal;
    o.dismiss_on_move = false;
    o.esc_closes = false;  // the owner decides when the menu goes away
    o.on_close = [this, gen] {
        if(gen_ == gen) id_ = 0;  // closed behind our back (overlay_close_all)
    };
    o.on_paint = [this](OverlayId id) { paint(id); };
    id_ = overlay_open(std::move(o));
}

void Menu::paint(OverlayId id) {
    overlay_clear(id);
    overlay_set_footer(id, footer_);
    const size_t rows = static_cast<size_t>(rows_);
    if(sel_ < top_) top_ = sel_;
    else if(sel_ >= top_ + rows) top_ = sel_ - rows + 1;
    if(top_ == sel_)
        while(top_ > 0 && items_[top_ - 1].header) --top_;

    // Same Catppuccin Mocha palette as the buffer defaults (cursorline etc.)
    const Style base = theme_ui("ui.menu", Style{});
    const Style selected =
        theme_ui("ui.menu.select", Style{.bg = 0x313244, .attrs = ATTR_BOLD});
    const Style marker_st = theme_ui("ui.menu.marker", Style{.fg = 0xb4befe});
    const Style kind_st = theme_ui("ui.menu.kind", Style{.attrs = ATTR_BOLD});
    const Style detail_st = theme_ui("ui.menu.detail", Style{.fg = 0x6c7086});
    const Style dir_st = theme_ui("ui.menu.dir", Style{.fg = 0x9399b2});
    const Style off_st = theme_ui("ui.menu.disabled", Style{.attrs = ATTR_DIM});
    const Style match_st =
        theme_ui("ui.menu.match", Style{.fg = 0xfab387, .attrs = ATTR_BOLD});
    const Style header_st =
        theme_ui("ui.menu.header", Style{.fg = 0xb4befe, .attrs = ATTR_BOLD});

    const int x0 = off_ + 1;
    const int icon_x = x0 + (kinds_ ? 2 : 0);
    const int label_x = icon_x + icon_w_;
    for(size_t r = 0; r < rows; ++r) {
        const size_t idx = top_ + r;
        const int y = off_ + static_cast<int>(r);
        if(idx >= items_.size()) {  // only a fixed menu has empty rows
            overlay_put(id,
                        off_,
                        y,
                        std::string(static_cast<size_t>(inner_), ' '),
                        base);
            continue;
        }
        const MenuItem& it = items_[idx];
        if(it.header) {
            overlay_put(id,
                        off_,
                        y,
                        std::string(static_cast<size_t>(inner_), ' '),
                        base);
            Style h = base;
            style_patch(h, header_st);
            overlay_put(id, x0, y, clip_cells(it.label, inner_ - 2), h);
            continue;
        }
        Style row = base;
        if(idx == sel_) row = selected;
        else if(it.disabled) style_patch(row, off_st);

        overlay_put(
            id, off_, y, std::string(static_cast<size_t>(inner_), ' '), row);
        if(idx == sel_) {
            Style mk = row;
            style_patch(mk, marker_st);
            overlay_put(id, off_, y, "\u258c", mk);
        }
        if(kinds_ && it.kind) {
            Style k = row;
            style_patch(k, kind_st);
            overlay_put(id, x0, y, std::string(1, it.kind), k);
        }
        if(icon_w_ && !it.icon.empty()) {
            Style ic = row;
            if(it.icon_fg != 0xFFFFFFFF) ic.fg = it.icon_fg;
            overlay_put(id, icon_x, y, it.icon, ic);
        }
        const std::string label = clip_cells(it.label, lw_);
        overlay_put(id, label_x, y, label, row);
        if(it.dim_to > 0) {  // "src/foo/" part of a path, dimmed
            Style dd = row;
            style_patch(dd, dir_st);
            overlay_put(id,
                        label_x,
                        y,
                        label.substr(0, std::min(it.dim_to, label.size())),
                        dd);
        }
        Style m = row;
        style_patch(m, match_st);
        for(const size_t o : it.hl) {
            if(o >= label.size()) continue;
            const size_t len = utf8_decode(label, o).len;
            overlay_put(id,
                        label_x +
                            text_width(std::string_view(label).substr(0, o)),
                        y,
                        label.substr(o, len),
                        m);
        }
        if(dw_ && !it.detail.empty()) {
            Style d = row;
            style_patch(d, detail_st);
            overlay_put(id, label_x + lw_ + 2, y, clip_cells(it.detail, dw_), d);
        }
    }
}
