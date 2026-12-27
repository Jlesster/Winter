// Local repairs for upstream grammars, applied by the installer. `build` runs
// in the grammar's directory before the parser is generated; a non-empty
// `injections` replaces the query the repo ships.
struct Fixup {
    std::string_view name, build, injections;
};
constexpr Fixup kFixups[] = {
    // tmux: newlines are whitespace to this grammar, so a command that
    // *requires* a trailing template takes it from the next line. Its queries
    // also hand `if -F '#{...}'` to bash (a comment there) and send format
    // strings to tmuxf for only five options.
    {"tmux",
     R"SH(sed -i 's/^\( *\)\$\.template,$/\1optional($.template),/' grammar.js
rm -f src/parser.c src/grammar.json)SH",
     R"scm(((shell) @injection.content
  (#not-match? @injection.content "^#[{\\[]")
  (#set! injection.language "bash"))

((shell) @injection.content
  (#match? @injection.content "^#[{\\[]")
  (#set! injection.language "tmuxf"))

((string) @injection.content
  (#match? @injection.content "#[{\\[]")
  (#set! injection.language "tmuxf"))

((comment
  (body) @injection.content)
  (#set! injection.language "comment"))
)scm"},
};
