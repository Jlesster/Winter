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

#include "shell.hpp"
#include <fcntl.h>
#include <spawn.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#include <cerrno>
#include <cstddef>
#include <cstdlib>
#include "file.hpp"

ShellResult shell_run(const std::string& cmd, const std::string* input) {
    ShellResult r;
    int in_fd = -1;
    if(input) {
        char path[] = "/tmp/winter-XXXXXX";
        in_fd = mkstemp(path);
        if(in_fd != -1) {
            unlink(path);
            if(!write_all(in_fd, *input) || lseek(in_fd, 0, SEEK_SET) == -1) {
                close(in_fd);
                in_fd = -1;
            }
        }
    } else {
        in_fd = open("/dev/null", O_RDONLY);
    }
    if(in_fd == -1) {
        r.ok = false;
        return r;
    }
    int p[2];
    if(pipe(p) == -1) {
        close(in_fd);
        r.ok = false;
        return r;
    }
    const pid_t pid = fork();
    if(pid == -1) {
        close(in_fd);
        close(p[0]);
        close(p[1]);
        r.ok = false;
        return r;
    }
    if(pid == 0) {
        dup2(in_fd, 0);
        dup2(p[1], 1);
        dup2(p[1], 2);
        close(in_fd);
        close(p[0]);
        close(p[1]);
        execlp("bash", "bash", "-c", cmd.c_str(), static_cast<char*>(nullptr));
        execlp("/bin/sh", "sh", "-c", cmd.c_str(), static_cast<char*>(nullptr));
        _exit(127);
    }
    close(in_fd);
    close(p[1]);
    char buf[4096];
    for(;;) {
        const ssize_t n = read(p[0], buf, sizeof buf);
        if(n > 0) r.out.append(buf, static_cast<size_t>(n));
        else if(n < 0 && errno == EINTR) continue;
        else break;
    }
    close(p[0]);
    int st = 0;
    while(waitpid(pid, &st, 0) == -1 && errno == EINTR) {}
    r.code = WIFEXITED(st) ? WEXITSTATUS(st) : 128 + WTERMSIG(st);
    return r;
}

extern "C" char** environ;

// Hands a web link to the desktop's default handler, detached and without a
// shell parsing the URL (it travels as $1). Only web and mail links.
bool open_url(const std::string& url) {
    const bool ok = url.starts_with("http://") || url.starts_with("https://") ||
                    url.starts_with("mailto:");
    if(!ok) return false;
    const char* argv[] = {"sh",
                          "-c",
                          "xdg-open \"$1\" >/dev/null 2>&1 &",
                          "sh",
                          url.c_str(),
                          nullptr};
    posix_spawnattr_t attr;
    posix_spawnattr_init(&attr);
    posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETSID);
    pid_t pid = 0;
    const int rc = posix_spawnp(
        &pid, "sh", nullptr, &attr, const_cast<char* const*>(argv), environ);
    posix_spawnattr_destroy(&attr);
    if(rc != 0) return false;
    int st = 0;  // the shell backgrounds xdg-open and exits at once
    while(waitpid(pid, &st, 0) == -1 && errno == EINTR) {
    }
    return true;
}
