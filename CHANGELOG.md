# Changelog

All notable changes to winter are documented here. The format follows
[Keep a Changelog](https://keepachangelog.com/en/1.1.0/), and the project uses
[Semantic Versioning](https://semver.org/) (pre-1.0: minor bumps may break things).

## [0.2.2] - 2026-12-27

### Added

- **Config format detection** by content (TOML, YAML, INI, JSON, hyprlang,
  nginx, git config) for `.conf`, `.local` and extensionless files.
- **LSP installs for `pkg:generic` packages**, using `source.download` or
  `source.build`.
- Missing parsers for injected languages are requested automatically.
- `; extends` in a user query file appends to the installed query instead of
  replacing it.
- The `tmuxf` grammar, and local fixes to the `tmux` grammar and injections.
  Reinstall with `:TSInstall tmux`; this now needs the `tree-sitter` CLI and
  `node`.
- Kotlin string escape highlighting, and `->` as an operator in C and C++.

### Changed

- File name and path rules now live with each parser entry, with more names
  recognised.
- Generic extensions such as `.conf` no longer pick a language on their own.
- String escapes are red instead of pink.
- `Ctrl+Backspace` in the integrated terminal deletes the previous word.

### Fixed

- Queries with patterns the installed grammar rejects now load, skipping only
  those patterns.
- `:TSInstall` finds queries in per-language folders, installs injection
  queries, and reports an error if no highlights query is found.
- LSP attach detects the file type the same way highlighting does.
- Semantic `string` tokens no longer override tree-sitter highlighting.
- Shifting a block leaves indentation untouched when its width doesn't change.
- A `monitor=` line alone no longer marks a file as hyprlang.

## [0.2.1] - 2026-12-16

Indentation for Kotlin, HTML and XML is rewritten to follow the document
instead of a depth guess, XML gets the same tag editing as HTML, and cursor
motions no longer split multi-codepoint characters.

### Added

- **XML editing.** XML shares HTML's tag machinery: `<` / `>` auto-pair, typing
  `>` closes the tag, `<a>|</a>` splits onto its own lines, and Enter indents
  after an open tag. XML has no void or flat tags, so `<br>` is an ordinary
  open element and `<html>` nests its children. `<![CDATA[ ... ]]>` is skipped
  when counting open tags, and attribute values quoted with `'` are tracked as
  well as `"`.
- Rainbow delimiters understand tree-sitter-xml (`STag`, `ETag`,
  `EmptyElemTag`, `Name`), so XML tags are coloured by depth like HTML.

### Changed

- **HTML and XML use a text-based indent engine** instead of the tree-sitter
  `indents.scm` queries. A line sits one level inside the line that opened its
  innermost unclosed element and a closing tag lines up with its opener, so a
  half-typed document indents like a finished one and a 2-space file stays
  2-space. Enter, `=` and typing a closing tag now all use the same model.
  - `<html>` children stay flush, as before. XML has no flat tags.
  - Attribute continuation lines align under the first attribute when it shares
    the `<tag` line, otherwise one level in. A lone `>` or `/>` aligns with `<`.
  - HTML optional end tags (`<li>`, `<p>`, `<td>`, `<tr>`, `<option>`, ...) are
    understood, and void elements never open a level.
  - Comments, CDATA, `<pre>`, `<textarea>` and `<script>` / `<style>` bodies are
    never reindented. The closing `</script>` line itself is aligned.
  - `=` over a range is one forward pass, about 1.2 ms per call on a 16k-line
    file.
  - `indent_engine=1` still forces the tree-sitter queries, for comparison.
- Typing `>` now re-indents the line from the engine, not only for closers, so
  `</div>` aligns with the line that opened the `<div>`, and `<li>` after an
  unclosed `<li>` corrects itself once the tag is finished.
- Enter in HTML/XML asks the engine first. The text heuristic remains only as a
  fallback where the engine abstains (comments, `<pre>`, script bodies). `o`
  likewise prefers the engine over the heuristic.
- Cursor motions (`h`, `l`, `$`, `f`/`t`/`F`/`T` and their repeats, operator
  `l`, and clamping to the last character) move by grapheme cluster instead of
  by code point.

### Fixed

- **Kotlin wildcard imports** (`import a.b.*`) no longer indent the next line as
  a continuation. A trailing `*` was read as a multiplication.
- **Kotlin nullable types** (`String?`) no longer continue onto the next line; a
  trailing `?` only continues after a space (a ternary-style `cond ?`).
  A trailing elvis `?:` now continues.
- **Braceless headers**: a line ending in `)` only counts as an `if` / `for` /
  `while` header when that `)` closes the header's own parenthesis. `if (x) foo()`
  no longer indents the following line in languages without `;`.
- Emoji and other multi-codepoint characters left their last 3 bytes behind when
  moved over with the cursor.
- Closing-tag dedent no longer depends on "one level less than the current
  line"; it follows the opener, so mixed-indent files are not "corrected"
  against a depth counter.

### Internal

- `WINTER_VERSION` is `0.2.1`.
- `MarkupScan` (a text-only tag scanner) and `markup_ws()` live in `indent.cpp`;
  `from_tree()` and `reindent_lines()` route html/xml through it.
- `edit.cpp` gains `is_tag_lang()` and `xml_buf()`; the HTML-only checks became
  html-or-xml checks.
- `motion.cpp` gains `gfwd()` / `gback()` grapheme helpers.
- README: logo path and title fixed, line count updated.

### Known issues

- Kotlin multi-line supertype lists (`object Foo : Bar(),` followed by
  `Baz {`) still indent wrongly; a comma at brace level is ambiguous with enum
  entries and `when` conditions.
- A line that starts with `.filter`, `?:` or `<li>` can't be predicted from an
  empty Enter line; it corrects when the line is reindented with `=`.

## [0.2.0] - 2026-12-15

winter gets its own language-server package manager (`:lsp install`), much
broader filetype detection, asynchronous highlighting queries, built-in
completion sources, and HTML-aware editing.

### Added

#### Language servers
- **`:lsp install|uninstall|update|list|sync|info`**: winter's own Mason.
  Recipes come from a prebuilt `lspdb.json` (nvim-lspconfig definitions joined
  with mason-registry recipes, published as Winter-LSPDB) that winter keeps
  fresh in the background. Backends: GitHub release assets, npm, PyPI, cargo
  and Go. Packages land in `<data>/lsp/packages/<pkg>/` with executables in
  `<data>/lsp/bin/`; nothing is installed system-wide and PATH is untouched.
  A failed reinstall leaves the previous version in place.
- A server winter installed wins over one on PATH; a server that is nowhere
  gives a hint instead of a failed spawn. Winter-managed servers are enabled
  automatically, and buffers that lacked a server pick it up once installed.
- Servers start in the file's project root: `root_markers` are walked up from
  the file, `workspace_required` is honoured, and a fixed `root_dir` wins.
- A picker for browsing, installing and updating servers, with live progress.

#### Filetypes
- Detection now consults linguist's `heuristics.yml` for extensions several
  languages share (`.h` as C/C++/Objective-C, `.m`, `.pl`, `.ts`, ...), path
  tails and application config directories (`~/.ssh`, `~/.config/hypr`,
  `/etc/nginx`), `#!` / `env -S` shebangs, and, as a last resort, a parse
  probe with the installed config-style grammars.
- `jsonl` as a narrower kind of `json`: highlighting and servers are
  unchanged, formatters can differ.

#### Editing
- **Colour literal preview** (`colorhl`, short `chl`, on by default): `#rgb`,
  `#rgba`, `#rrggbb`, `#rrggbbaa`, `0xRRGGBB` and `rgb()` / `rgba()` show
  their colour inline.
- **HTML**: `<` and `>` auto-pair (in C/C++ only after `#include`, in HTML only
  where a tag can start), typing `>` closes the tag, `<div>|</div>` splits
  onto its own lines, and indent follows open tags (`<html>`, `<head>` stay
  flush).
- `:wqall` / `:wqa` and the Vim aliases `xall` / `xa`.

#### Completion
- **Built-in sources** answer from the buffer when a server knows nothing about
  the file (mesonlsp returns nothing in `meson.options`) or none is running.
  They merge with server items, and the server's item wins on a label clash.
- Callables from servers that send bare names (neocmakelsp) get their call
  parentheses added.

#### Terminal and UI
- **`K` opens the web link under the cursor** in the browser, falling back to
  the most recent link above. It follows URLs wrapped over several rows and
  leaves trailing punctuation off.
- Pickers gain an optional **preview pane** (`on_preview`), reflow when the
  terminal is resized, and rank recent items with a small decaying bonus.
- `winter.format.plan()` returns what would run on the current buffer, for
  checking a `by_ft` table.

#### Diagnostics for development
- `WINTER_STARTUP_LOG=<file>` appends per-stage startup timings.
- `WINTER_TS_NOPRUNE=1` compiles highlight queries unpruned, for comparison.

### Changed

- **Highlight queries compile on a worker thread** and patterns whose captures
  the theme never styles are pruned first, which was most of the cost of
  opening a file. Injection `#offset!` (same-row) and `#gsub!` metadata are
  supported, and HTML-like grammars use per-depth tag handling.
- Undo and redo send the exact edit to the language server instead of a
  full-text `didChange`.
- Large buffers: wrap computation is memoised per frame, off-screen marks are
  skipped, files are read with one exact-size allocation, and markdown skips
  reparsing while you type (it parses once typing pauses). Anchors in the
  piece table are O(1) to remove and use generation-tagged handles, so a stale
  id can never reach another anchor. Typing appends grow the rightmost piece
  in place.
- Shared string and file helpers moved into `strutil.hpp`.
- Build: `lua` resolves with the subproject fallback, `threads` is a
  dependency, and `tests/` is skipped for cross builds.
- Startup pins the malloc mmap and trim thresholds.

### Fixed

- A selection that starts above the viewport now paints its visible part.
- clangd answering from a stale preamble no longer cancels the refresh paint.
- Completion no longer discards a pending reply when you keep typing the same
  word; the menu refilters against the longer prefix.
- A language server killed by a signal reports `128 + signal`.
- Rainbow delimiters broke as soon as an open or close went out of view.
- Pasting in a python file constantly indented +1 due to scanning for previous
  non blank lines only.

### Removed

- `src/operator.hpp`.

## [0.1.4] - 2026-11-26

Test cases added to tests/meson.build and validity checked. all 24 tests pass.
accompanying version bump

### Added

- License change and header insertion across src files

## [0.1.3] - 2026-11-26

Documentation grows Java: `lwjgl` and any other Javadoc-backed docset can be
built from jars your build tools already downloaded, `:DocRemove` removes
installed docsets, and `:DocInstall` completion no longer stalls the editor.
Editing gains `J`, a digit-wise `A-a` / `A-x`, and a number-conversion popup on
`K`.

### Added

#### Offline documentation
- **`:DocRemove {slug...}`** deletes installed docsets. A base name such as
  `lua` works when exactly one version is installed; with several it refuses
  and lists them, so removal never guesses. Every argument is resolved before
  anything is deleted, so a typo in the second does not half-apply the first.
  The recent-lookups list and `index.md` are updated, and a doc split showing a
  removed page falls back to `index.md`. It is refused while an install or
  update job is running. Tab completes installed slugs, versions included.
- **Javadoc docsets.** A new `JAVADOC` row kind in `src/docsets.inc` builds a
  docset from `-javadoc.jar` files, merging one jar per `group:artifact` into
  one docset. Jars your build tools already fetched are used first (the Maven
  repository from `settings.xml` or `~/.m2/repository`, `/usr/share/maven-repo`,
  the Gradle cache, `/usr/share/javadoc`); only when none is found does it
  download from Maven Central. Each version is its own docset (`lwjgl~3.3.6`):
  `:DocInstall lwjgl` takes the newest found, `lwjgl~3.3.6` picks one, and
  `:DocUpdate` compares versions.
- **`lwjgl` is now installable** (core, GLFW, OpenGL, OpenAL and STB modules)
  and is searched first for `java` and `kotlin` files. LWJGL's core-profile
  twin classes (`GL11C`, `GL45C`, ...) keep their pages but no longer shadow the
  documented members of `GL11`, `GL45`, ...
- `:DocInstall <Tab>` offers the local Javadoc versions it finds (marked
  `local Javadoc`), and a base-name row shows how many versions exist.
- `winter --doc-locate <slug>`: prints the version and the jars or directories
  of local Javadoc for a slug. Exit status 1 means nothing was found locally.

#### Editing
- **`J` joins lines**, in normal mode (a count joins that many lines, minimum
  two) and in visual mode (the selected lines). Leading whitespace of the next
  line and trailing whitespace of the current one are dropped, and the glue is
  code-aware: no space after `(`, `[`, `->` or `::`, nor before `)`, `]`, `,`,
  `;`, `->`, `::` or a `.name` member access. The cursor lands on the join, and
  the whole join is one undo step.
- **`A-a` / `A-x` bump the single digit under the cursor**, wrapping `9` <-> `0`
  without carrying: on the `6` of `861` they give `871` / `851`, on the `9` of
  `891` they give `801`. A count adds that many steps. Nothing happens when the
  cursor is not on a digit.

#### Hover
- **`K` on a hex, binary or octal literal** (`0xFF`, `0b101`, `0o755`, `0755`)
  shows the value in every base instead of asking the language server: dec,
  hex, bin and oct, plus a signed `iN` reading when the top bit is set and
  `f32` / `f64` when the digits fill that width exactly. A run of four or more
  `0`/`1` digits with leading zeros (`00000111`) reads as binary, with its C
  octal value on the last row. Decimals, reals and versions still go to the
  language server.

### Changed
- **Normal-mode `C-a` / `C-x` now bump the decimal digit run under (or after)
  the cursor**, which is what `A-a` / `A-x` did before: `1.2.3` -> `1.3.3`,
  `3.99` -> `4.00`. Visual-mode `C-a` / `C-x` and `g C-a` / `g C-x` are
  unchanged.
- **Action names.** `edit.increment` and `edit.decrement` carry that behaviour
  now, and `edit.increment_int` / `edit.decrement_int` are gone, replaced by
  `edit.increment_digit` / `edit.decrement_digit` on `A-a` / `A-x`. A config that
  binds these by action name needs updating.

### Fixed
- **Lag in `:DocInstall <Tab>`.** Every keystroke re-parsed `catalog.json`,
  re-read every installed `meta.json` once per candidate, and re-walked the
  Maven and Gradle caches. The catalogue, the installed set, the local Javadoc
  scan (refreshed at most every five minutes) and the candidate list are now
  cached and invalidated by file modification time, so a keystroke only filters
  a ready list.
- Installing a docset no longer discards every loaded doc index. Each index is
  re-read only when its own `index.tsv` changed.

### Internal
- `WINTER_VERSION` is `0.1.3`.
- `hover_present` builds the `K` popup for both language-server and number
  hovers.
- New library functions: `num::describe`, `doc::remove_docset`,
  `doc::find_javadoc`, `doc::javadoc_for` and `doc::import_javadoc`.
- Formatting-only changes in `builtin_actions.cpp`, `edit.cpp`, `edit.hpp`,
  `doc.cpp`, `doc_core.cpp` and `doc_core.hpp`.

## [0.1.2] - 20/11/2026

Offline documentation arrives: `:Doc` looks up the name under the cursor in
docsets stored on disk, and `:DocInstall` / `:DocUpdate` keep them current. The
`K` popup is rebuilt on real windows, and file-type detection learns to read
dotfile layouts.

### Added

#### Offline documentation
- **`:Doc[!] [name | show [slug]]`** shows the documentation for the name under
  the cursor (or the one you give) in a split, rendered as markdown. Docsets
  for the buffer's file type are searched first; `!` shows the saved HTML copy.
  Inside the split, `K` on a link follows it.
- **`:DocInstall[!] [slug... | all]`** downloads and converts docsets.
  Without arguments it lists everything on offer with `*` on installed ones;
  `all` installs the missing ones from winter's own list, and `!` redoes the
  installed ones too. A base name such as `lua` installs the newest version;
  `lua~5.3` picks one.
- **`:DocUpdate[!] [slug]`** refreshes the installed docsets, or all of them
  without an argument. It also refreshes the list of what DevDocs offers
  (saved as `catalog.json` in the docs directory), even when nothing is
  installed yet. Docsets that are already current are skipped; `!` rebuilds
  anyway.
- **Every DevDocs docset can be installed**, not just the ones winter knows
  about. `:DocInstall <Tab>` completes the whole catalogue, one entry per
  docset; versioned names (`lua~5.4`) only appear once you type the `~`.
- **Library docsets built from upstream markdown:** `nlohmann_json`, `sdl3`
  and `sdl2`. winter downloads the repository at its current branch head,
  converts the pages itself and records the commit, so `:DocUpdate` only
  rebuilds when upstream changed. Needs `git`, `curl` and `tar`.
- **`src/docsets.inc`** is the single list of docsets winter knows about: the
  scope separator and code fence of each, which file types search it first, and
  where the markdown-built ones come from. Adding a library is one row.
- Options `doc_breaks` (one sentence per line when shown, default on),
  `doc_table_width` (tables wider than this become lists, 0 = window width) and
  `save_html` (keep the original HTML when installing).
- `winter --doc-resolve`, `--doc-check` and `--doc-build`: headless entry points
  the install job runs.

#### Hover popup
- **Panes are real windows.** `K` opens the popup, and a second `K` focuses it;
  from there ordinary normal mode works: motions, counts, search, visual mode
  and yank. Only a few keys belong to the popup itself, and every `<C-w>` key
  is handled there so a no-op never leaks into the editor.
- **Links in hover text** are followed from the popup: web and mail links open
  in the desktop's default handler, `file://` links open as a buffer.
- Window, split and buffer commands close the popup first.

#### Markdown
- **Inline formatting** in rendered markdown: `[text](url)` links (underlined,
  and a link that wraps across lines stays one link), bare `http(s)://` URLs,
  `<url>`, `**strong**` and `*emphasis*`, with snake_case left alone.
- **Converter anchor tags** (` {#id}` at the end of a heading or term) are
  hidden in the rendered view but stay in the file so links can jump to them.
- **Version tags** such as `(since C++17)`, `(until C++11)` and `(removed in
  C++20)` are shown as dim italic annotations. Theme key: `md.version`.

#### Language support
- **File-type detection reads more of the file and its place on disk.**
  - Directory rules place files with no (or a generic) extension: `~/.config/zsh/aliases`,
    `tmux/keys.conf`, `fish/functions/x`.
  - A vim modeline (`# vim: set ft=zsh :`), the shebang (including
    `#!/usr/bin/env -S` and `#! nix-shell -i`) and a few shell/tmux-only
    constructs are consulted last.
  - `/nix/store/<hash>-` prefixes and `.local` / `.bak` / `~` suffixes are
    ignored, and a symlink is followed when its own name matched nothing, so
    home-manager and stow managed dotfiles resolve.
  - The head of the buffer used for detection grows from the first line to the
    first 1 KiB.
- **`:ft` explains itself**, e.g. `tmux via directory 'tmux'; parser: tmux`.
- **Automatic parser install** (`ts_autoinstall`, default `1`). When a file
  wants a grammar that isn't built, it is installed in the background, once per
  language per session (a failure is not retried). Until it lands, a close
  grammar highlights the file, such as bash for zsh. Set it to `0` to get the
  old "`:TSInstall`" hint instead.
- Parser installs check for `git`, `curl` and a C compiler up front and say how
  to get the missing one on NixOS and Arch.

#### Editor
- **File tree: `e`** widens the pane to the longest visible name, and again to
  revert. The pane returns to normal when the tree loses focus.
- The picker can start with text already in its input.

### Fixed
- **`gD` (go to declaration)** was registered under the `lsp.definition`
  action name, colliding with `gd`. It is now `lsp.declaration`.
- **Insert with `a`, `A` and `I`** now updates the remembered cursor column, so
  moving up or down straight afterwards uses the column you started typing at.
- **Hover popup panes** no longer show a gutter or indent guides, and don't
  scroll past the end.
- The file picker's preview detected the language from the first line only; it
  now sees the same 1 KiB as the editor.

### Internal
- `WINTER_VERSION` is `0.1.2`.
- `reattach_syntax` lives in `file.cpp` (`buffer_reattach_syntax`) and
  re-resolves each buffer's language, so a rebuilt parser also reaches files
  that were using a fallback.
- Formatting-only changes in `builtin_actions.cpp`, `lsp_actions.cpp`,
  `registry.cpp` and `registry.hpp`.

## [0.1.1] - 2026-11-19

The editor grows from a single-window editor into something you can live in:
splits, an integrated terminal, multiple cursors, registers, marks and folding,
backed by a much larger Lua API and a more complete LSP client.

### Added

#### Editing
- **Multiple cursors.** Add the next match or all matches, add a cursor above or
  below, skip a match, remove the last cursor, step between cursors, and split a
  selection into one cursor per line. Snippets expand at every cursor, and
  completion requests hide the extra cursors' words from the language server so
  the main cursor's context stays intact.
- **Registers.** A proper register module: numbered, named, small-delete and
  black-hole registers, plus the system clipboard through `+` and `*`.
- **Marks.** `a`-`z` marks follow edits, `A`-`Z` marks persist across files.
  `'x` and `` `x `` jump, and also work as operator motions (`d'a`, ``y`a``).
  `:marks` lists them in a picker.
- **Number bumping.** `<C-a>` / `<C-x>` understand binary, hex, octal, real,
  version and identifier-suffix numbers, selected by the new `numformats`
  option (`all`, `none` or a list). Visual `g<C-a>` / `g<C-x>` increment
  progressively.
- **Folding.** Block folding with pluggable providers (tree-sitter queries or
  indentation, configured through `winter.fold.setup`). New options:
  `foldminlines`, `foldlevelstart`, `foldcloser`.
- **Unicode.** Grapheme-cluster segmentation and emoji / wide-character width
  handling for cursor movement and rendering.

#### Windows and panels
- **Splits.** `:split`, `:vsplit`, `:new`, `:vnew`, `:only`, `:close`, `:wincmd`,
  `CTRL-W` navigation and resizing (`resize_step` sets the step).
- **tmux pane navigation.** `CTRL-W h/j/k/l` carries on into neighbouring tmux
  panes at the edge of the editor (`tmux_nav`, `tmux_wrap`).
- **Integrated terminal.** `:Term [toggle|focus|new|next|prev|N|float|bottom|close|kill]`
  runs a real PTY with a built-in VT emulator, docked at the bottom or floating.
- **Build/run output panel.** `:Output [toggle|bottom|float|full|focus|close|kill|rerun|prev|next]`
  and `<space>O`. Show output in a bottom dock, a float, or a full buffer
  (`output_mode`, `output_height`, `output_auto`).
- **Error parsers for `javac` and `gradle`**, so `:gradle` failures land in the
  quickfix list.
- `:notifications` shows the status message history.

#### Language support
- **Layered file-type detection**: file names and patterns, extensions,
  installed-grammar metadata, synced GitHub linguist data, and content checks
  for generic config files. Use `:ft` to inspect or override.
- `:TSUpdate[!] [lang]` refreshes the grammar list and rebuilds outdated grammars.
- **`winter.ts`:** tree-sitter syntax trees and queries from Lua.

#### LSP
- **Semantic tokens:** delta updates, a `workspace/semanticTokens/refresh`
  handler, one request in flight per document (newer requests supersede older
  ones, with `$/cancelRequest`), and automatic retry with backoff when a server
  returns nothing yet or cancels. Token types and modifiers can be themed
  (`lsp.<type>`, `lsp.<type>.<modifier>`, `lsp.mod.<modifier>`), with built-in
  styling for `defaultLibrary` and `readonly`.
- **Rename** now asks the server first (`prepareRename`).
- **Workspace diagnostics.** `:Diagnostics[!]` opens a picker for the buffer, or
  for every file with diagnostics when `!` is given, including files that are not
  open.
- **Hover popup** is split into panes (signature, docs, ...) that scroll
  independently; pressing `K` again focuses the popup.
- `:MarkdownReveal` shows the raw markdown under the cursor.

#### Lua API
- New namespaces: `winter.api` (read and edit any buffer by stable id, with a
  change feed and buffer handles), `winter.win`, `winter.term`, `winter.ts`,
  `winter.fold`, `winter.mark`, `winter.reg`, `winter.fs`, `winter.json`,
  `winter.shell`, `winter.errparser`, `winter.plugin`, and `winter.normal` /
  `winter.feedkeys` for driving the editor with key notation.
- An embedded Lua runtime layer (buffer handles, `winter.g` / `winter.b`
  variables, `winter.validate`, `winter.tbl`, `winter.str`, `winter.inspect`).
- New events: `buf_new`, `buf_close`, `yank_post`, `lsp_attach`, `lsp_detach`,
  `win_new`, `win_enter`, `win_leave`, `win_close` and `key`.
- Full reference in [`docs/lua-api.md`](docs/lua-api.md); type stubs in
  `lua/meta/winter.lua` updated to match.

#### Themes
- Bundled `dracula`, `rosepine` and `tokyonight` themes in `lua/themes/`
  (alongside `catppuccin` and `gruvbox`).

#### Packaging and project
- **Nix flake** (`flake.nix`) with a `packages.default` build and a dev shell.
  Tree-sitter and grammar sources are pinned as flake inputs because Meson cannot
  download wraps inside the Nix sandbox.
- README rewritten to cover the full feature set.
- New Meson test suites: `fold`, `vt`, `pty`, `term_keys` and `num`; grapheme
  handling is covered by the existing `utf8` test.

### Changed
- **Install location.** Bundled Lua files install to
  `<prefix>/<sysconfdir>/xdg/winter` instead of a hard-coded `/etc/xdg/winter`,
  and the same path is compiled in so bundled themes are found after install.
  This is what makes installs under a custom prefix (such as Nix) work.
- **Lua detection.** Meson now falls back to the `lua` pkg-config name when
  `lua5.4` is not found. Previously the fallback could never run, because a
  missing `lua5.4` aborted configuration.
- The example `lua/init.lua` is reorganised into labelled sections and gains a
  `greet` knob and the new themes.

### Removed
- **`quit_times` option.** It had no effect in 0.1.0. A config that still sets
  `winter.opt.quit_times` will now fail with `unknown option 'quit_times'`, so
  delete that line.
- The Makefile. Build with Meson (`meson setup builddir && ninja -C builddir`).

### Known issues
- The Nix package builds with `doCheck = false` because `pty_test` needs
  `forkpty`.

[0.2.2]: https://github.com/Jlesster/Winter/compare/v0.2.1...v0.2.2
[0.2.1]: https://github.com/Jlesster/Winter/compare/v0.2.0...v0.2.1
[0.2.0]: https://github.com/Jlesster/Winter/compare/v0.1.4...v0.2.0
[0.1.4]: https://github.com/Jlesster/Winter/compare/v0.1.3...v0.1.4
[0.1.3]: https://github.com/Jlesster/Winter/compare/v0.1.2...v0.1.3
[0.1.3]: https://github.com/Jlesster/Winter/compare/v0.1.2...HEAD
[0.1.2]: https://github.com/Jlesster/Winter/compare/v0.1.1...v0.1.2
[0.1.1]: https://github.com/Jlesster/Winter/compare/v0.1.0...v0.1.1
[0.1.0]: https://github.com/Jlesster/Winter/releases/tag/v0.1.0
