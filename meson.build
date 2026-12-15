project(
  'winter',
  ['c', 'cpp'],
  version: '0.2.0',
  default_options: [
    'cpp_std=c++23',
    'warning_level=3',
    'buildtype=debugoptimized',
  ],
)

sub_opts = ['warning_level=0', 'werror=false']
ts_dep = dependency('tree-sitter', default_options: sub_opts)
lua_dep = dependency('lua', version: '>=5.4', default_options: sub_opts)

fs = import('fs')
grammars = get_option('ts_grammars')
lang_deps = []
lang_syms = []
queries = ''
indents = ''
foreach g : grammars
  sp = subproject('tree-sitter-' + g)
  n = g.replace('-', '_')
  queries += '{"@0@", R"scm(@1@)scm"},\n'.format(n, sp.get_variable('highlights_scm'))
  ifile = 'queries' / n / 'indents.scm'
  if fs.exists(ifile)
    indents += '{"@0@", R"scm(@1@)scm"},\n'.format(n, fs.read(ifile))
  endif
  lang_syms += 'X(@0@)'.format(n)
  lang_deps += dependency('tree-sitter-' + g)
endforeach
configure_file(
  input: 'src/ts_queries.inc.in',
  output: 'ts_queries.inc',
  configuration: configuration_data({'QUERIES': queries}),
)
configure_file(
  input: 'src/ts_indents.inc.in',
  output: 'ts_indents.inc',
  configuration: configuration_data({'INDENTS': indents}),
)

add_project_arguments('-DWINTER_TS_LANGS(X)=' + ' '.join(lang_syms), language: 'cpp')

confdir = get_option('winter_confdir')
add_project_arguments('-DWINTER_CONFDIR="@0@"'.format(confdir), language: 'cpp')

trux = dependency('trux')
deps = [
  ts_dep,
  trux,
  dependency('threads'),
] + lang_deps + [lua_dep]

sources = files(
  'src/bufedit.cpp',
  'src/buffer.cpp',
  'src/buflist.cpp',
  'src/build.cpp',
  'src/builtin_actions.cpp',
  'src/builtin_motions.cpp',
  'src/chord.cpp',
  'src/colorhl.cpp',
  'src/columns.cpp',
  'src/command.cpp',
  'src/comment.cpp',
  'src/complete.cpp',
  'src/complete_local.cpp',
  'src/diag.cpp',
  'src/doc.cpp',
  'src/doc_ast.cpp',
  'src/doc_core.cpp',
  'src/doc_html.cpp',
  'src/dock.cpp',
  'src/edit.cpp',
  'src/edit_bus.cpp',
  'src/editor.cpp',
  'src/errparse.cpp',
  'src/events.cpp',
  'src/extend.cpp',
  'src/external.cpp',
  'src/file.cpp',
  'src/filetype.cpp',
  'src/fold.cpp',
  'src/fold_buf.cpp',
  'src/format.cpp',
  'src/format_run.cpp',
  'src/fuzzy.cpp',
  'src/glyphs.cpp',
  'src/grapheme.cpp',
  'src/gutter.cpp',
  'src/indent.cpp',
  'src/indent_calc.cpp',
  'src/indent_model.cpp',
  'src/indent_scan.cpp',
  'src/input.cpp',
  'src/inputbox.cpp',
  'src/job.cpp',
  'src/json.cpp',
  'src/jumplist.cpp',
  'src/loop.cpp',
  'src/lsp_actions.cpp',
  'src/lsp_apply.cpp',
  'src/lsp_client.cpp',
  'src/lsp_config.cpp',
  'src/lsp_db.cpp',
  'src/lsp_edit.cpp',
  'src/lsp_install.cpp',
  'src/lsp_nav.cpp',
  'src/lsp_picker.cpp',
  'src/lsp_reader.cpp',
  'src/lsp_recipe.cpp',
  'src/lsp_rename.cpp',
  'src/lsp_root.cpp',
  'src/lsp_sync.cpp',
  'src/lua_json.cpp',
  'src/main.cpp',
  'src/make.cpp',
  'src/mark_actions.cpp',
  'src/markdown.cpp',
  'src/markdown_buf.cpp',
  'src/marks.cpp',
  'src/menu.cpp',
  'src/motion.cpp',
  'src/multicursor.cpp',
  'src/normal.cpp',
  'src/num.cpp',
  'src/operator.cpp',
  'src/options.cpp',
  'src/output.cpp',
  'src/overlay.cpp',
  'src/parser.cpp',
  'src/picker.cpp',
  'src/piece.cpp',
  'src/preview.cpp',
  'src/prompt.cpp',
  'src/pty.cpp',
  'src/quickfix.cpp',
  'src/reg.cpp',
  'src/registry.cpp',
  'src/render.cpp',
  'src/replace.cpp',
  'src/script.cpp',
  'src/script_api.cpp',
  'src/script_buf.cpp',
  'src/script_ext.cpp',
  'src/script_fs.cpp',
  'src/script_json.cpp',
  'src/script_keys.cpp',
  'src/script_mark.cpp',
  'src/script_reg.cpp',
  'src/script_runtime.cpp',
  'src/script_ts.cpp',
  'src/script_win.cpp',
  'src/search.cpp',
  'src/shell.cpp',
  'src/snippet.cpp',
  'src/state.cpp',
  'src/statusline.cpp',
  'src/syntax.cpp',
  'src/syntax_indent.cpp',
  'src/term_keys.cpp',
  'src/term_panel.cpp',
  'src/terminal.cpp',
  'src/theme.cpp',
  'src/tree.cpp',
  'src/ts_provider.cpp',
  'src/tsq.cpp',
  'src/undofile.cpp',
  'src/virt.cpp',
  'src/vt.cpp',
  'src/watch.cpp',
  'src/window.cpp',
  'src/window_ed.cpp',
)

incls = include_directories('.')

executable(
  'winter',
  sources: sources,
  include_directories: incls,
  dependencies: deps,
  install: true,
)

if not meson.is_cross_build()
  subdir('tests')
endif

install_subdir('lua', install_dir: confdir, strip_directory: true)
