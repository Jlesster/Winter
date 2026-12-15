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

#include <malloc.h>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <string_view>
#include <vector>
#include "buflist.hpp"
#include "builtin.hpp"
#include "doc_core.hpp"
#include "editor.hpp"
#include "events.hpp"
#include "external.hpp"
#include "file.hpp"
#include "format.hpp"
#include "input.hpp"
#include "job.hpp"
#include "loop.hpp"
#include "lsp_db.hpp"
#include "parser.hpp"
#include "render.hpp"
#include "script.hpp"
#include "snippet.hpp"
#include "terminal.hpp"
#include "tree.hpp"
#include "watch.hpp"
#include "window_ed.hpp"

void init_editor() {
    E.buffers.push_back(std::make_unique<Buffer>());
    E.cur = 0;
    E.cx = 0;
    E.cy = 0;
    E.rx = 0;
    E.row_offset = 0;
    E.col_offset = 0;
    E.status_message.clear();
    E.status_message_time = 0;
    int rows, cols;
    if(get_window_size(&rows, &cols) == -1) die("get_window_size");
    render_resize(rows, cols);
    snippet_init();
}

namespace {
// WINTER_STARTUP_LOG=/tmp/w.log winter ...  appends per-stage startup times.
struct Lap {
    using clk = std::chrono::steady_clock;
    FILE* f = [] {
        const char* p = std::getenv("WINTER_STARTUP_LOG");
        return p ? std::fopen(p, "a") : nullptr;
    }();
    clk::time_point t0 = clk::now(), last = t0;
    static double ms(clk::duration d) {
        return std::chrono::duration<double, std::milli>(d).count();
    }
    void operator()(const std::string& what) {
        if(!f) return;
        const auto n = clk::now();
        std::fprintf(
            f, "%8.2f  +%7.2f  %s\n", ms(n - t0), ms(n - last), what.c_str());
        std::fflush(f);
        last = n;
    }
};
}  // namespace

int main(int argc, const char* argv[]) {
    mallopt(M_MMAP_THRESHOLD, 128 * 1024);  // pins it: no dynamic growth
    mallopt(M_TRIM_THRESHOLD, 128 * 1024);
    // headless helpers for :DocInstall / :DocUpdate (the job runs this binary)
    if(argc > 1 && std::string_view(argv[1]).starts_with("--doc-"))
        return doc::cli_main(argc, argv);
    Lap lap;
    enable_raw_mode();
    tmux_announce(true);
    std::atexit([] { tmux_announce(false); });
    lap("raw mode + tmux");
    init_editor();
    lap("init_editor");
    loop_init();
    job_init();
    watch_init();
    external_init();
    install_winch_handler();
    register_builtins();
    lap("loop/job/watch/builtins");
    const bool lua_ok = script_init();
    lap("script_init");
    format_init();
    if(lua_ok) script_load_config();
    lap("format_init + user config");
    parser_autorefresh();
    lap("parser_autorefresh");
    lsp_db_autorefresh();
    lap("lsp_db_autorefresh");
    bool open_config = false;
    std::vector<std::string> files;
    for(int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if(a == "-c" || a == "--config") {
            open_config = true;
            continue;
        }
        files.emplace_back(a);
    }
    if(open_config) buffer_open(script_config_dir() + "/init.lua");
    for(const auto& f : files) {
        buffer_open(f);
        lap("open " + f);
    }
    editor_set_status_message(
        "HELP: CTRL-S/:w = save | CTRL-Q/:q = quit | / = search");
    if(const std::string& err = script_last_error(); !err.empty())
        editor_set_status_message("Lua: {}", err.substr(0, err.find('\n')));
    if(lua_ok) events_emit("ready");
    bool first_frame = true, hl_logged = false;
    while(1) {
        editor_refresh_screen();
        if(first_frame) {
            lap("first frame");
            first_frame = false;
        }
        if(!hl_logged && E.buf().syntax.highlighted()) {
            lap("highlights ready");  // the worker's query, adopted and drawn
            hl_logged = true;
        }
        editor_process_key();
    }
    return 0;
}
