# svlens CLI reference

This page is the reference for the command-line contract shared by every
mode: help pages, option syntax, exit codes, error messages, filelists, and
`svlens all`. Per-mode option lists are in the help pages themselves
(`svlens help <mode>`); this page explains the rules behind them.

- [Help pages](#help-pages)
- [Option syntax](#option-syntax)
- [Exit codes](#exit-codes)
- [Error messages](#error-messages)
- [Source files and filelists](#source-files-and-filelists)
- [Desktop workflow](#desktop-workflow)
- [Offline network explorer](#offline-network-explorer)
- [conn reference](#conn-reference)
- [cdc reference](#cdc-reference)
- [metrics reference](#metrics-reference)
- [svlens all](#svlens-all)

## Help pages

- `svlens --help` -- usage lines for every mode, quick-start examples, the
  exit-code summary, the product boundary, and a docs pointer
  (`<prefix>/share/doc/svlens/`, the release archive's `docs/`, and
  <https://github.com/babyworm/svlens/tree/main/docs>)
- `svlens help check` / `svlens check --help` -- compilation without structural reports
- `svlens help conn` / `svlens conn --help` -- connectivity options and contract
- `svlens help cdc` / `svlens cdc --help` -- CDC options and contract
- `svlens help metrics` / `svlens metrics --help` -- metrics options and contract
- `svlens help all` / `svlens all --help` -- combined-run contract
  (`both` remains an alias of `all`)
- `svlens --version` / `svlens <mode> --version` -- `svlens <version>` or
  `svlens <mode> <version>`

Each structural analysis help page has the sections `Usage`, `Required`, `Common`, `Outputs`,
`Examples`, `Exit Codes`, `Limitations` and `Notes` (metrics adds
`Metrics-specific`), and lists `-h, --help`. The usage lines are the same in
the root help and in each mode's page:

```text
svlens check [OPTIONS] [--top <module>] {-f <filelist> | <SV_FILES...>}
svlens conn [OPTIONS] --top <module> {-f <filelist> | <SV_FILES...>}
svlens cdc [OPTIONS] --top <module> {-f <filelist> | <SV_FILES...>}
svlens metrics [OPTIONS] --top <module> {-f <filelist> | <SV_FILES...>}
svlens all [OPTIONS] [--conn-* ...] [--cdc-* ...] [--metrics-* ...] --top <module> {-f <filelist> | <SV_FILES...>}
svlens help [check|conn|cdc|metrics|all]
```

Use `svlens check` to compile sources and run slang's post-elaboration
checks, including conflicting drivers. Omit `--top` to infer all roots,
including designs with hierarchical references between top modules.
No structural report is written. The analysis modes still require a top.

An unknown mode or help topic, or `svlens` with no arguments, prints the
error and the usage on stderr and exits 255. `svlens <mode>` with no
arguments prints `svlens <mode>: error: no input given (see 'svlens help
<mode>')` and exits 255. Help printed because of an error always goes to
stderr; requested help goes to stdout.

## Option syntax

- An option that takes a value accepts `--name value` and `--name=value`
  in every mode (`--top=soc_top`, `--format=json`, `--output=reports`).
- A single-value option (`--top`, `-o/--output`, `--format`, `--sdc`,
  `--waiver`, `--sync-stages`, `--baseline`, ...) may be given once.
  Repeatable options say so in their help (`--sync-cell`,
  `--glitch-free-mux-cell`).
- An empty value (`--top ""`, `-o ""`, `--expect "$UNSET_VAR"`), including a
  value written `<option>=` with nothing after `=` (`--top=`, `-U=`,
  `--timescale=`), is an error, not a missing option, so a CI script with an
  unset variable fails closed. This holds for the slang options below too:
  `-I ""`, `-y ""`, `-v ""`, `-U ""`, `-D ""`, `--libext ""`,
  `--suppress-warnings ""`, `--std ""` and `--timescale ""` (for example
  `-I "$INC"` with `INC` unset) stop the run.
- A value option at the end of the command line, or followed by another
  option, has no value and is an error. A value that starts with `-` and a
  digit (`-o -1`, `--depth -1`) is a value.
- Numeric values must be whole numbers in range: `--sync-stages` at least 2;
  metrics `--max-depth`, `--lane-min-width`, `--max-for-unroll` and `--topk`
  at least 1; conn `--depth` at least -1; none above 2147483647.
- Options svlens does not know are passed to slang (`-I`, `-D`, `--std`,
  `-v`, `-y`, `--timescale`, `--ignore-unknown-modules`, ...). An option that
  slang does not know either is an unknown option, so a typo still stops the
  run.
- slang options use the same wording as svlens options. A single-value one
  given twice (`--std`, `--timescale`) is `<option> given more than once`,
  an unknown one is `unknown option '<option>' (see 'svlens help <mode>')`,
  and an empty value is `<option> requires a non-empty value`. The option is
  named without the `=value` it was given with: `--timescale given more than
  once`, not `--timescale=1ps/1ps given more than once`, and
  `unknown option '--bogus'` for `--bogus=1`. Repeatable slang options
  (`-I`, `-D`, `-y`, `-v`, ...) may be given more than once.
- The exact wording of each of these errors is in
  [Error messages](#error-messages).
- Precedence: a help request wins over every other problem, then a version
  request, then errors. `svlens cdc --sync-stages --help` shows the help, and
  `svlens all --version --top` prints the version and exits 0. In `svlens all`,
  `--conn-help`, `--cdc-help` and `--metrics-help` show the `svlens all` help
  (run `svlens help conn` for conn's own option list).

## Exit codes

This is the one place that states the exit-code contract; the help pages
repeat it per mode.

| Mode | 0 | 1-254 | 2 | 255 |
|---|---|---|---|---|
| `check` | accepted | 1 on compiler rejection | -- | invalid options, unreadable inputs or tool error |
| `conn` | no counted finding | number of counted findings, capped at 254 | -- | error |
| `cdc` | no VIOLATION (and no CAUTION with `--strict`) | number of VIOLATIONs, plus CAUTIONs with `--strict`, capped at 254 | -- | error |
| `metrics` | analysis completed | -- | a root regressed and `--fail-on-regression` was given | error |
| `all` | every analysis returned 0 | the largest of the three analysis exit codes | (metrics regression) | error |

- **conn counted findings** are active issues at or above `--fail-on`
  (`error`, `warn`, `info`, `none`; default `info`, which counts every active
  issue; `none` counts none), plus, with `--fail-on-diff`, every added,
  removed or changed connection and every new issue in the `--diff`
  comparison. Waived issues never count.
- **cdc counts** VIOLATION crossings; `--strict` adds CAUTION crossings.
  CONVENTION, INFO and WAIVED crossings never count.
- **metrics** has no count: it exits 2 only for a regression under
  `--fail-on-regression`.
- **all** returns the largest of the conn, cdc and metrics exit codes, so a
  metrics regression (2) can be hidden by a larger conn or cdc count; read
  `conn_exit_code`, `cdc_exit_code` and `metrics_exit_code` in
  [`svlens_summary.json`](schema/svlens_summary.md) when the difference
  matters.
- **255 means svlens could not do the job**: an unknown option, a missing,
  empty, repeated or out-of-range value, an input file that is missing,
  unreadable, empty where content is required, or malformed, a compile or
  elaboration failure (including an unknown `--top`), an output directory
  that cannot be created, a report that cannot be written, or a current
  directory that is no longer accessible. An error message on stderr names
  the cause. Usage, input-file and output-directory errors are found before
  anything is compiled or written.
- `--help` and `--version` exit 0.

Exit codes 1-254 are counts, not error codes, so CI can treat `255` as "the
tool failed" and anything else as "the tool ran". The cap keeps a count of
255 or more from looking like a tool failure.

## Error messages

svlens's own error and warning lines start with `svlens <mode>: error:` or
`svlens <mode>: warning:` (`svlens all:` in `svlens all`, `svlens: error:`
for the root dispatcher), and every error exits 255. The same problem is
worded the same way in every mode:

| Problem | Message |
|---|---|
| A single-value option given twice | `svlens <mode>: error: <option> given more than once` |
| A value option with no value (last on the command line, or followed by another option) | `svlens <mode>: error: <option> requires a value` |
| An empty value (`--top ""`, `--top=`, `-o ""`) | `svlens <mode>: error: <option> requires a non-empty value` |
| An option neither svlens nor slang knows | `svlens <mode>: error: unknown option '<option>' (see 'svlens help <mode>')` |
| No `--top` | `svlens <mode>: error: --top <module> is required (see 'svlens help <mode>')` |
| A number that is not a whole number, or is below the option's minimum (`--depth`, `--sync-stages`, `--topk`, ...) | `svlens <mode>: error: <option> requires an integer >= <minimum>, got '<value>'` |
| A whole number above 2147483647 for one of those options | `svlens <mode>: error: <option> '<value>' is out of range (maximum 2147483647)` |
| A value outside the option's fixed set (`--format`, conn's `--fail-on`, metrics' `--roots`) | `svlens <mode>: error: invalid <option> '<value>' (expected <a>, <b>, or <c>)`; `svlens all` adds why for `--metrics-format`: `invalid --metrics-format 'md' (expected json); svlens all writes the metrics report as JSON only (...)` |
| An unknown mode or help topic | `svlens: error: unknown mode '<name>' (expected check, conn, cdc, metrics, or all)`, or `unknown help topic '<name>' (...)`, followed by the usage |
| An input file that does not exist | `svlens <mode>: error: <option> '<path>': cannot open file` |
| An input file that exists but cannot be read | `svlens <mode>: error: <option> '<path>': cannot open file: <OS reason>`, for example `cannot open file: Permission denied` or `cannot open file: Is a directory` |
| An input file with bad content | `svlens <mode>: error: <option> '<path>': <reason>` |
| An output directory that cannot be created | `svlens <mode>: error: cannot create output directory (-o) '<dir>': <reason>` |
| The current directory was deleted | `svlens <mode>: error: current directory is not accessible: <reason>` |

- `<option>` is the option as typed: `-o` or `--output`. In `svlens all` an
  analysis option is named with its prefix, for example
  `--cdc-format given more than once` or
  `--conn-waiver 'w.yaml': cannot open file`. A prefixed option the analysis
  does not have also names the analysis: `svlens all: error: unknown option
  '--conn-bogus' (svlens conn has no option '--bogus'; see 'svlens help
  conn')`.
- Input files are the `-f` / `-F` filelists in every mode; conn's `--waiver`,
  `--expect`, `--sgdc`, `--convention`, `--user-rules` and `--diff`; cdc's `--sdc`, `--sgdc`,
  `--waiver`, `--declare`, `--cdc-config` and `--clock-yaml`; and metrics' `--baseline`.
  All of them are checked before any source is compiled.
- The unknown-option message also covers options that reach slang's own
  parser: pass-through options on the command line and options inside a
  filelist. When the option came from a filelist, a `hint:` line says so and
  shows how to skip it with `--cmd-ignore` (see [Directives](#directives)),
  and a closing `svlens <mode>: error: invalid compiler option (slang's error
  is shown above)` line follows the hint.
- The output directory is checked with the options, before compiling, in
  every mode, and nothing is written when it fails. A file in the way -- a
  file, a path under a file (`file/sub`) or a file written with a trailing
  slash (`file/`) -- fails with `Not a directory`; a parent that cannot be
  created fails with the operating system's reason. `svlens all` checks the
  root and its `conn/`, `cdc/` and `metrics/` subdirectories first.
- A source file that slang cannot read is one line:
  `svlens <mode>: error: '<path>': <reason>` (for example
  `No such file or directory`).
- A compile or elaboration failure ends with `svlens <mode>: error:
  compilation failed with N error(s); see the diagnostics above`. An unknown
  `--top` ends with `svlens <mode>: error: top module '<name>' not found in
  the compiled sources (...)`.
- `svlens <mode>: warning: <file>:<line>: slang reads this constant in reverse
  (...)` names an assignment pattern with index keys (`'{0: 8'h11, 1: 8'h22}`)
  for an array with a descending range. Results can be wrong where the design
  uses that constant. List the elements in order without keys instead. The
  pattern can stand in a function that a constant calls. svlens does not see a
  call that stands in the condition of a generate block itself.

### Check order

When a command line has more than one problem, svlens stops at the first
one, found in the same order in every mode:

1. the syntax of svlens's own options: a missing, empty or repeated value, a
   flag given a value (`--strict=1` is `--strict does not take a value`),
   `-f` / `-F` without a filelist, and in `svlens all` an unprefixed or
   unknown analysis option;
2. a value the parser reads as it goes: `--depth`, `--sync-stages` and the
   numeric metrics options (`--topk`, `--max-depth`, ...);
3. a missing `--top`;
4. the other option values (`--format`, `--fail-on`, `--roots`, ...);
5. the output directory (`-o`);
6. the input files named by options (`--waiver`, `--sdc`, `--baseline`, ...);
7. while compiling: the `-f` / `-F` filelists, then the options passed to
   slang. slang's option problems (an unknown option, a missing, empty or
   repeated value) are all reported at once, one line each.

`svlens all` checks every analysis's options and `-o` before any analysis's
input files, in the order conn, cdc, metrics. One exception: `svlens all`
checks `--metrics-format` and the output root (`-o`) before conn's and cdc's
option values.

Examples: `svlens conn a.sv --top top --depth x --depth 1` reports `--depth
given more than once`; `svlens metrics a.sv --top top --topk 0 --roots`
reports `--roots requires a value`; `svlens cdc a.sv --format bogus` (no
`--top`) reports `--top <module> is required (see 'svlens help cdc')`;
`svlens all a.sv --conn-depth x` (no `--top`) reports `--conn-depth requires
an integer >= -1, got 'x'`; and `svlens all a.sv --top top --conn-waiver
nope.yaml --cdc-format bogus` reports the invalid `--cdc-format`, not the
missing waiver. `svlens all a.sv --top top -o <file> --conn-format bogus`
reports the `-o`, while `svlens conn a.sv --top top -o <file> --format bogus`
reports the format.

### Other stderr lines

Other lines on stderr do not start with `svlens <mode>: error:` or
`warning:`:

- Before that last line, a compile failure prints slang's located
  diagnostics: `file:line:col: error: message` (and slang's `note:` lines)
  with the source line and a caret. A diagnostic without a location gets the
  `svlens <mode>: error:` prefix. Only errors are shown; held-back warnings
  are counted in `note: N warning(s) not shown; svlens prints only errors when
  compilation fails`. slang's `--diag-*` and color options apply.
- `hint:` lines go with an error and suggest a fix: a filelist path that
  exists only from the current directory (printed while the filelist is
  read, so it can come before the error line), a path to quote, a filelist
  option to skip with `--cmd-ignore`, or the slang option
  `--ignore-unknown-modules` for a module or interface that has no definition
  (vendor IP, black boxes). With that option, cdc can miss a read of a
  synchronizer's first stage by an undefined module. For example, if
  `vendor_ip u(.x(s1));` also reads `s1` in `s1 <= a; s2 <= s1;`, the
  crossing can stay INFO `two_ff` (exit 0). `--extended-checks` flags
  the instance as INFO `Setup_blackbox`. Supply its definition to check
  how the module uses `s1`.
- `svlens metrics --fail-on-regression` reports a regression with
  `svlens metrics: N root(s) regressed vs baseline '<path>'
  (--fail-on-regression, exit 2)` (`svlens all: ...` in `svlens all`). It is
  not an error: the exit code is 2, and the reports are written.

## Source files and filelists

Give sources as positional files (`svlens conn top.sv sub.sv --top top`) or
through filelists (`-f` / `-F`). Use filelists for real projects.

**svlens reads filelists itself.** It expands `-f` and `-F` before slang
sees the command line, so the rules below are svlens rules, not slang's or a
simulator's.

### Paths

- A `-f` / `-F` argument **on the command line** is relative to the current
  directory.
- Every relative path **inside a filelist** -- source files, `-I` /
  `+incdir+` directories, `-y` / `-v` paths, path-valued pass-through options
  (`--isystem`, `-C`, `--libmap`, `--suppress-warnings`,
  `--suppress-macro-warnings`) and nested `-f` / `-F` filelists -- resolves
  from the directory of the filelist that contains it. This holds for `-f`
  and `-F` alike and at every nesting level.
- `-F` is identical to `-f` in svlens; it is accepted for slang/VCS
  command-line compatibility.
- This differs from slang's own `-f` (and VCS `-f`), which resolve entries
  from the current directory, and from tools where only `-F` is
  filelist-relative. A filelist written for those tools with paths relative
  to the project root must be rewritten relative to its own directory, or
  use absolute or `$VARIABLE` paths.
- When a path does not exist from the filelist's directory but does from the
  current directory, svlens prints a `hint:` that names the filelist's
  directory.

Example: with `my_soc/rtl/filelist.f`, run from `my_soc/`:

```text
# rtl/filelist.f  (relative paths resolve from this file's directory)
-I include
-D SYNTHESIS
pkg/soc_pkg.sv
top/soc_top.sv
sub/cpu.sv
sub/bus.sv
sub/uart.sv
```

```bash
svlens conn -f rtl/filelist.f --top soc_top
```

### Syntax

- Entries are whitespace-separated tokens; a line may hold several.
- Double quotes group a token: `"my dir/a.sv"`. A backslash escapes a blank:
  `my\ dir/a.sv`.
- For compatibility with one-path-per-line filelists, an unquoted line of
  plain paths whose blank-separated pieces do not all exist, but which names
  an existing file as a whole, is read as that one path. Quoting is the
  reliable form: blanks inside `-I` / `-v` / `-y` / `+incdir+` values, or on
  a line that also holds an option, always split. When a source path split at
  its blanks leaves a missing piece and its pieces joined again (or each
  directory in them that contains a blank) exist, svlens adds a hint that
  names just that path and how to quote it, also on a line that holds an
  option: `my dir/a.sv b.sv` and `+incdir+lib my dir/a.sv` both get
  `quote it ("my dir/a.sv")`. A blank inside an option's value (`+incdir+inc
  dir`, `-I inc dir`, `-v my lib.sv`, `-y my dir`) gets no hint; the errors
  name the pieces it was split into.
- Comments: `//` or `#` at the start of a line or after whitespace (so
  `a.sv//x` and `+define+URL=http://host` are not cut), and `/* ... */`.
- Environment variables: `$VAR`, `${VAR}` and `$(VAR)` expand from the
  environment. An undefined variable is an error naming the variable and
  `file:line`. Write `\$` for a literal `$` (for example a define value such as
  `\$display`).
- A UTF-8 byte-order mark and CRLF line endings are accepted.

### Directives

svlens handles these itself (relative paths as above):

| Directive | Meaning |
|---|---|
| `-I <dir>`, `-I<dir>`, `--include-directory <dir>`, `+incdir+<a>[+<b>...]` | include directories |
| `-D <M[=V]>`, `-D<M[=V]>`, `--define-macro <M[=V]>`, `+define+<A>[=v][+<B>...]` | macro defines (one macro per `+`) |
| `--std <v>`, `--std=<v>` | language version |
| `-y <dir>`, `--libdir <dir>` | library directory |
| `-v <file>`, `--libfile <file>` | library file: its modules are used only when instantiated, never as extra tops |
| `-Y <ext>`, `--libext <ext>`, `+libext+<ext>[+...]` | library file extensions |
| `-f <file>`, `-F <file>` | nested filelist |

Any other `-` or `+` token is passed to slang unchanged, with its value when
slang's option takes one. slang rejects options it does not know, so
simulator-only flags such as `-sverilog`, `+v2k` or `+lint=all` stop the
run with `svlens <mode>: error: unknown option '<option>' (see 'svlens help
<mode>')`, followed by a `hint:` line saying that the option comes from a
filelist. Skip them with slang's `--cmd-ignore <option>,<number of values>`,
placed before `-f`:

```bash
svlens conn --cmd-ignore -sverilog,0 --cmd-ignore +v2k,0 -f sim/files.f --top soc_top
```

The same `--std` value given on the command line and in a filelist (or in two
filelists) is accepted; different values are an error.

### Filelist errors

These stop the run with exit 255 before any source is compiled, naming the
file (and the parent `filelist:line` for nested filelists): a filelist that
cannot be opened (top-level or nested), an empty `-f` path, a filelist that
includes itself (directly or through others), nesting deeper than 10 levels,
an option without a value or with an empty value (`--std=`, `-D ""`), an
unterminated quote, and an undefined environment variable. `+incdir+` and
`+define+` with nothing after the `+` are ignored, as simulators do.

A filelist follows the input-file wording of
[Error messages](#error-messages): `-f '<path>': cannot open file` when it
does not exist, `-f '<path>': cannot open file: <OS reason>` when it cannot
be read (for example `Is a directory`), `-f requires a non-empty value` for
an empty path, and `-f '<path>': line <n>: <reason>` for a problem inside it,
for example `-f 'rtl/files.f': line 3: --std requires a value` (`-F`
likewise). A nested filelist is named by its own path; when it cannot be
opened, the message adds where it was referenced and what it resolved to:
`-f 'sub/missing.f': cannot open file (referenced from top.f:1, resolved to
'<absolute path>')`. These filelist checks come after the input files named
by options (see [Check order](#check-order)).

## Desktop workflow

Run `svlens --gui` on a desktop with Python 3.8+ and Tk. Choose **Connectivity**,
**CDC** or **All**. Add RTL files in compilation order, a filelist (`-F`) or
include folders (`-I`). Enter the top module and choose an output directory.
The default is `reports` under the working directory. For CDC, optionally
select an SGDC and extended checks. Click **Run analysis**. The log shows
the command and its output. Edit the RTL and click **Run again** to refresh
the analysis. Reusing the output folder replaces reports with the same names.

For existing command lines, add `--gui` to `conn`, `cdc` or `all`. These
commands run without Python or Tk. The flag adds HTML alongside the requested
formats, even with `--format json` or `conn --format table`.

```sh
svlens cdc --top birch bench/agent_review/rtl/birch.sv --gui --format html
svlens all --top soc_top -F rtl/filelist.f --conn-format json --cdc-format json --gui
```

Each selected analysis opens a results list, with errors and violations
first. Click a row to open the exact finding in a separate graph window.
The list retains its filters, page and scroll position. The graph shares
the loaded snapshot, so a previous window still describes the previous run.
If popups are blocked, the graph opens inline. Use **Results** to go back.
**Network explorer** also works for a clean run.

Linux uses `xdg-open` and macOS uses `open`. If there is no display on
Linux or the opener fails to start, svlens prints the path to stderr.
Open that file locally. Desktop launch does not change the analysis exit
code. Codes 1 through 254 can still produce a report. An analysis or
output error (255) prevents automatic opening.

## Offline network explorer

Both `conn` and `cdc` include an interactive graph in `--format html` and
the default `--format all`. Try these two designs from the repository root.

```sh
svlens conn bench/agent_review/rtl/atlas.sv --top atlas --format html -o out
svlens cdc bench/agent_review/rtl/birch.sv --top birch \
  --sgdc bench/agent_review/receiver.sgdc --extended-checks \
  --data-delivery bench/agent_review/source.yaml --format html -o out
```

The examples intentionally produce findings and exit with codes 1 and 10,
respectively. Open `out/connect_report.html` or `out/cdc_report.html` directly
in a browser. Each file works offline and contains design names, RTL paths
and diagnostic evidence. Share it with the same care as the RTL.

1. In **Findings**, press `/` to search by rule, signal or ID. Filter by
   severity and by clock domain or instance. Enter prefers an exact ID or
   full signal name, even on a later page. If multiple registers share an
   exact name, select the intended row. For CDC, choose **Source**
   and **Target** independently or swap the two directions. **Unknown**
   matches endpoints without an assigned clock. In Birch, select `VIOLATION-1`.
   The highlighted path runs from `payload` on `src` (10 ns) to `result` on
   `dst` (13 ns). Check **Evidence** for assumptions and **Events** for the
   recorded data-hold counterexample when available. For a replayed divider,
   each generated step shows its additional parent edges. Select **Inspect FF**
   in either tab to follow the driver, then use Back to return to the finding.
   If replay stopped, **Evidence** explains which clock or limit blocked it.
   A candidate without a verified trace has no **Events** tab.
2. Click a wire to inspect its endpoints. Click a signal to see **Fan-in**
   and **Fan-out**. Follow `result` back through the control input `synced` to
   `meta`. The inspector shows clock edges, reset details, RTL locations and
   possible writes when recorded. Use **Signals** to start from any exported
   signal, including one without a finding.
   On a CDC **Path**, select a step with an indexed read. The inspector
   shows each candidate index and its range on the operand. For a direct
   FF connection with complete matching lanes, selecting an index also
   highlights that lane in the graph and **Bits** tab. **Operand preview**
   leaves the route unchanged when the mapping cannot be established.
   An index arithmetic advisory means the target synthesis tool may retain
   extra mux inputs. Compare the mapped D pins before excluding a path.
3. Set **Depth** from 1 to 5 to change the visible neighbourhood. This leaves
   analysis limits unchanged. Select **Pair only** on a CDC path to focus
   on its two endpoints. Select it again to restore the previous depth.
   Drag the background to pan, scroll to zoom and
   click the percentage to fit. With the graph focused, use `+`, `-` and
   `0`. Use Alt+Left or Alt+Right to revisit up to 120 selections, including
   the active evidence tab, filters and graph depth. Esc exits the expanded canvas.
4. **Full report** opens the active finding, including the one behind a
   graph walk or the selected results window. CDC filters that still match
   stay in effect. The table keeps up to 500 rows and pins a selection
   outside this range above the first 499 rows. The explorer pages through
   all matches, 60 at a time. For a connection issue, **Details** expands
   the matching module and highlights the issue. **Trace in network**
   returns to that finding. **Network explorer** restores the graph view.

### Networks for scripts

Use `--format json --network-json` to get findings and the graph used by
the viewer in one run. Neither mode needs a browser.

```sh
svlens cdc bench/agent_review/rtl/birch.sv --top birch --format json --network-json -o out/cdc
svlens conn bench/agent_review/rtl/atlas.sv --top atlas --format json --network-json -o out/conn
```

* Pair `cdc_report.json` with [cdc_network.json](schema/cdc_network.md).
  Follow a crossing from the launch FF to the capture FF, including
  available bit mappings and intermediate RTL steps. Treat partial
  traces as incomplete.
* Pair `connect_report.json` with [connect_network.json](schema/connect_report.md#port-network).
  Use the report for peer connections and the graph to continue through
  bindings and module internals.

The switch adds a file to the chosen output format. It leaves the exit
policy unchanged. Use a fresh directory for each run. Network files include
design names and source locations. `--rtl-context` adds source excerpts
only to the HTML report.

### RTL excerpts

Enable **Include RTL excerpts in HTML** in the desktop window or pass
`--rtl-context` to `conn`, `cdc` or `all`. Source excerpts are off by default.
The option adds an HTML report even with `--format json` or `conn --format table`.
Use `--gui` as well to open the results after analysis.

```sh
svlens cdc bench/agent_review/rtl/birch.sv --top birch \
  --sgdc bench/agent_review/receiver.sgdc --extended-checks \
  --data-delivery bench/agent_review/source.yaml --gui --rtl-context -o out
```

Open `VIOLATION-1` and click a file location or the **RTL** tab. In the two
menus choose **Possible write** at line 17 for `payload` and line 30 for
`result`. Compare the conditions on the two assignments with the clocks
shown in the graph. Possible writes include reset branches. Use **Events**
to inspect the recorded counterexample. The highlighted lines reflect your
selection and do not establish which branches executed.

When a source column is available, the viewer marks the token at that
UTF-8 byte position. Each excerpt scrolls independently to show the mark,
including on long lines with tabs. A location without a usable column
highlights the line only.

In connectivity reports, compare the source and destination bindings or
two overlapping drivers. For an open port, **Instance** shows the parent
instantiation when available. **Declaration** shows the port definition.
The instance location can point to the start of a multi-line port list.

**Review the HTML before sharing.** It contains source text, including
comments, from the analyzed buffers. The viewer works offline and does not
read later edits from disk. Rerun the analysis to refresh it. Previously
generated files and already open windows retain their original contents.

Each location includes up to three lines on either side. The exporter
prioritizes finding locations, then intermediate steps on CDC violation
paths, followed by caution paths. It keeps at most 131,072 distinct
source sites and 8 MiB of encoded excerpts per report. It skips lines longer
than 4,096 bytes, malformed text and conflicting file/line mappings.
**Partial RTL** flags omitted context. Unavailable locations can still carry
a filename and line number. These limits affect only the excerpts.

### Reading the graph

The trail above the graph lists signals in the order you visited them.
Arrows follow signal flow, so tracing a control input upstream shows
`result ← FF control synced`. Click a name to revisit that step, a link
to inspect it, or the return button to reopen the original finding.
Search jumps start a new trail. When two signals have several links,
choose the specific link in **Fan-in** or **Fan-out**.

In CDC, solid FF links show data dependencies and dashed links show control.
Clock relationship labels come from the reported directed FF pair.
An asynchronous pair can show **CDC**, while other links can show **Gated**,
**Divided** or **Same source**. An unlabelled link alone cannot establish safety.
The clock labels identify domains even when colors repeat. **Clock unknown**
means the report lacks a domain for that endpoint. Dotted report relations
can connect endpoints of a check without a direct FF dependency. First
receivers of an input appear as separate branches.

Select a CDC finding or a physical FF link to see the recorded **FF path**
above the graph. Select a step to open **Path**. It shows the rule, the
clock relationship, the synchronization result and any data-hold evidence
alongside the RTL location. Add `--rtl-context` to include the source lines.

For example, run this from the repository root. It reports two intentional
violations and exits with status 2.

```sh
svlens cdc tests/sv/cdc_path_logic.sv --top cdc_path_logic --gui --rtl-context -o out
```

Follow `payload_q` on `src_clk` through `forwarded`, `masked` (AND) and
`chosen` (MUX data) to `capture_q` on `dst_clk`. The other finding starts
at `select_q` on `sel_clk` and reaches the MUX select. Neither crossing
has a recognized synchronizer. Select **Events** to inspect the sequence
that violates data-hold. A **proven** data-hold result applies to the
modeled bits and assumptions. The structural check can still report an
asynchronous crossing without a recognized synchronizer.

In **Bits**, a label such as `mem[0,2,…,1022][7:0]` means only even
rows contribute to this mapping. Enter `[1022][7]` under **Launch bit**
and `7` under **Capture bit** to check that pair. The viewer uses the
declared row order and shows `[*]` when every row is included.

When a warning has **Arrivals**, the sender cannot change the settled
D value in the binary model. A transition can still produce a pulse
when its copies reach different logic inputs in sequence. Select
**Start** or a numbered rise to see the input levels and D result.
The `@` numbers refer to loads in the displayed expression. **Flip**
shows what happens if just the indicated fixed input changes level.
Follow **Trigger**, **Condition** or **Receiver** to inspect that FF.
**Back** restores the selected step. Check the synthesized fanout,
delays and sampling time before deciding whether to change the RTL.

For a shared RAM port, a **MUX true input** step can show the exact
signal that must be high during a write. Select **Follow enable** to
inspect a recorded control path into the same receiver. **Back** restores
the data path and selected bit. The viewer examines up to 256 control
mappings with complete evidence and skips partial edges. When the enable
comes from a primary input or no matching FF path is recorded, the
condition remains visible on its own. Scripts can read the same
[write guard](schema/cdc_network.md#write-conditions-along-a-ram-path).

For a replayed data-hold violation, select the previous clock edge, the
source change or the final sample above the **Events** list to jump to
that step. A first sample may have no earlier receiving edge. When the
source contributes through logic, the sample names a dependency.
**Periodic** has a separate trace and separate step numbers. These
controls work without a VCD file. You can zoom and pan the graph while
comparing the traces. Click the zoom percentage to fit it again.

If **Review INFO** lists `Setup_task`, some writes and their CDC paths
may be missing. With `--rtl-context`, click **Task call** or **Expansion
stopped** to see where expansion stopped. For an argument order conflict,
click **Shared write** to compare the caller and the function that writes
the shared signal. Evaluate the arguments in separate
blocking assignments in the intended order before calling the task.
For a **Local value unknown** notice, click **Local value** to find a
read or a conditional update that needs a previous value. Check every
read slice and every branch, including the path that skips the update.
When a function loop blocks analysis, the view identifies the argument,
local assignment or register affected. With `--rtl-context`, select
**Loop condition** or the other reported cause to inspect it next to
the caller. The second RTL location menu also includes the expression
which uses the function result.

For a numeric expansion limit, rerun `svlens cdc` with `--deep-tasks`
(or `svlens all --cdc-deep-tasks`). This raises [five per-call
limits](schema/cdc_report.md#crossings) and may cost more memory and time.
It leaves the CDC rules and formal data-hold depth unchanged. Check for
remaining `Setup_task` entries before relying on the list of crossings.
A larger budget cannot resolve an ambiguous evaluation order or an unknown value.

When branches reach the same FF, use the route selector next to
**Example path** or **Partial trace**. The selector starts with up to two
examples. It prefers one data and one control route when both exist.
Selecting a route highlights the first differing step. The active wire
is solid for data and dashed for control. Back restores your selection.

Open **Bits** to filter the retained mappings by data or control and by
launch or capture bit. Enter a declared index such as `5` or `[2][3]`.
For a split FF without declaration bounds, use its zero-based FF offset.
The list shows 32 ranges per page. Selecting a row highlights both FFs
and their wire. A **Path** row also shows the recorded intermediate
signals for that mapping. Click a signal to inspect the assignment
and its location. **Pins only** means the report has no ordered RTL steps
for that mapping.
Partial mappings may omit dependencies even when a filter has no results.

Try `tests/sv/cdc_path_mixed.sv` with `--top cdc_path_mixed`. In the same
FF pair, `payload_q[0]` feeds the MUX data input through `masked`, while
`payload_q[1]` drives its select through `control_branch`. The rule and
data-hold result apply to the pair. A recorded structural branch does
not prove that a counterexample used it.

The selected FF labels show the slice and how many bits it covers.
**Lane mapping** pairs positions, even through logic that changes values.
**Range dependency** means the logic can mix bits. **Control dependency**
means the source can affect which value is captured. **Possible dependency**
marks a variable selection, such as a row chosen by an index.

Try `tests/sv/cdc_path_slices.sv` to follow `launch_q[13:10]` into
`capture_q[1:4]`. The indices follow each RTL declaration. For a split
writer or a complex layout, **FF offsets** count from zero at the low
end of the modeled FF. In `tests/sv/cdc_path_permute.sv`, both mappings
visit the same signals. Use the selector to switch between the two halves.

For fixed arrays, the graph uses the entire storage width. Try
`tests/sv/cdc_path_memory.sv` with `--top cdc_path_memory`. The path from
`rows[2][3:0]` to `low` uses four of the 32 bits in four eight-bit words.
The path to `live` shows an example word selected by `rd`. A different
address can select a different word. Selections spanning words use FF
offsets. The signal inspector also shows the number and width of words
when the element is a scalar or a simple vector.

Each step identifies an RTL signal, port or assignment. One expression can
contain more operations than its label. **Partial trace** means the selected
FF pair may be missing lane mappings. When one source loses lanes to
sampling, a sibling with retained bit mappings shows **Example path**.
The RTL steps are representative. The capture still shows the reason
and location of the trace limit. Open **Partial inputs** on that receiver,
link or finding to see which recorded launch FFs have incomplete traces.
Select a source to inspect its own clock, mappings and findings. **Back**
restores the filter. If a whole source could be missing, all recorded
pairs entering that FF remain partial. An unresolved link can lack a
path. Report-only relations have no FF strip. The viewer expands up to
2,048 steps per selection. The HTML collector retains up to 250,000
distinct steps, 32 MiB of signal names, 16,777,216 fragment pairs and
4,194,304 intermediate branch choices. These limits affect only the
display. The analysis and JSON remain unchanged.

In connectivity, **Open output** refers to the parent connection. The signal
can still have readers inside the instance. **Bit gaps** marks a partially
undriven input. **Disjoint bits** means the selected ranges do not overlap
along the walk. The explorer carries offsets across one-to-one connections
and copies in either direction. It resets the range when you reverse direction
or cross logic or an uncertain mapping. A dotted dependency can include logic
inside an instance. **Approximate mapping** needs RTL review. A trail without
a warning does not establish bit continuity. Use [`--trace`](#--trace) to
check bit propagation.

**Partial view** limits drawing to 40 signals and usually up to 65 links.
Select a signal to filter longer neighbour lists or load 40 more entries
at a time. **Dependency export limited** is a separate warning. The HTML
file contains at most 250,000 supplementary input/output dependency pairs.
Missing pairs cannot be traversed in that file.

## conn reference

Defaults: output directory `./connect_reports/`, `--format all`
(`json`, `md`, `csv`, `dot`, `html` and the stdout table).

### CI gating

- `--strict-width` (`--conn-strict-width` in `all`) makes all
  `WIDTH_MISMATCH` findings errors, including sign and zero extension.
  It conflicts with `--no-check-width`. The risk assessment still
  distinguishes lost data bits from padding. Combine with `--fail-on error`
  to count only active errors. The default threshold also counts warnings
  and informational findings.
- Width checks include direct child bindings to local wires and parent
  ports without a peer instance. For a packed concatenation or a cast on
  an input, the check compares its result width with the port width.
  Equal endpoints joined through a wider wire can still incur an implicit
  extension. The tool reports the padding once for that path.
- `MULTIPLE_DRIVERS` is an error by default. `--no-check-drivers`
  (`--conn-no-check-drivers` in `all`) disables this check.
  `--ignore-nc` excludes matching ports. An internal wire with the
  same leaf name remains in scope. See the [overlap offsets](schema/connect_report.md).
- `--warn-partial-inputs` (`--conn-warn-partial-inputs` in `all`) changes
  `UNDRIVEN_INPUT` from ERROR to WARN only for a directly connected wire
  gap with evidence of a driven lane in the same binding. Open or wholly
  floating inputs, register captures and gaps propagated through an
  upstream copy keep ERROR. Unknown padding gives no drive evidence.
  This option conflicts with `--no-check-undriven`. Risk records are unchanged.
- `--check-undriven-nets` (`--conn-check-undriven-nets` in `all`) reports
  `UNDRIVEN_NET` errors for proven gaps on directly read local wires of
  up to 4,096 bits. A fixed child port slice can coexist with local
  reads of other lanes. Input and register findings own their reported
  bits. The local check runs independently of `--no-check-undriven`.
- `--check-unread-inputs` (`--conn-check-unread-inputs` in `all`) enables
  `UNREAD_INPUT` warnings for whole integral inputs with no reference
  in the elaborated hierarchy. Findings are per instance. A reference
  to any lane, an alias or an assertion guard can keep the port in use.
- `--check-unread` (`--conn-check-unread` in `all`) enables `UNREAD_OUTPUT`.
  This warning identifies a child output whose direct binding is the sole
  reference to a whole local integral signal in the elaborated hierarchy.
  Any additional reference, including a bit read, alias or second writer,
  excludes that signal. Ports, initialized signals and selected or
  concatenated targets are excluded. An open output still uses
  `DANGLING_OUTPUT`. The warning names the driving port and local signal.
- `--fail-on <level>` (`error|warn|info|none`, default `info`) chooses which
  active issues count toward the exit code. `--fail-on error` lets warnings
  and info through; `--fail-on none` never counts issues (use it with
  `--fail-on-diff`).
- `--diff <baseline connect_report.json>` compares connections and issues
  against a reviewed baseline. The comparison is printed and written to
  `connect_report.json` under `diff`. A missing, unreadable or malformed
  baseline is an error (exit 255).
- `--fail-on-diff` (with `--diff`) counts each added, removed or changed
  connection and each new issue. Resolved issues do not count.
- A connection is changed when its status, its ports' widths or its
  connected bits change.
- Issues are matched across runs by type, severity, rule id, port, source and
  dest, with the detail text used only to pair duplicates, so a severity
  change is a resolved issue plus a new one. Source-text findings
  (port `<file>:<line>`) are matched by type, severity, rule id, file (the same
  trailing path components, so `a.sv`, `../a.sv` and `/work/a.sv` match) and
  message, nearest line first. Inserting lines above a finding or running
  from another directory is therefore not a change.
- `-q` writes the reports but prints only a one-line summary.

See [`waiver-baselines.md`](waiver-baselines.md) for the rollout recipe.

### Waivers

`--waiver <yaml>` takes a list of entries:

```yaml
waivers:
  - id: CONN-001                   # optional
    pattern: "soc_top.u_dbg.*"     # glob over the issue's port locator
    type: DANGLING_OUTPUT          # '*', a rule_id, or an issue type
    reason: "debug-only port"      # recommended (optional for conn YAML)
    owner: soc-infra               # optional
    date: "2026-12-10"             # optional
```

Use `source: <exact locator>` instead of `pattern` for an exact match. The
port locator is the issue's `port` field: a hierarchical port path, or
`<file>:<line>` for source-text findings, with the file relative below the
run directory and absolute otherwise, never `../` as typed. Issue
types are `WIDTH_MISMATCH`, `TYPE_MISMATCH`, `DANGLING_OUTPUT`,
`MULTIPLE_DRIVERS`, `UNDRIVEN_INPUT`, `UNDRIVEN_NET`, `UNREAD_INPUT`, `PROTOCOL_INCOMPLETE`, `CONVENTION`, `EXPECT_MISSING`,
`EXPECT_FORBIDDEN`, `SYNTH_RISK` and `UNREAD_OUTPUT`. Unknown keys and unknown types are
errors (exit 255); a null `type` is an error, not `*`. A conn waiver file that
holds the CDC key `crossing` is rejected with a hint to use `--cdc-waiver` in
`svlens all`. An inline waiver is a source comment on, or on the line above,
the declaration of the issue's port (for connection issues, the driving
output port); its `reason:` is required:

```systemverilog
// svlens: waive DANGLING_OUTPUT path=soc_top.u_bus.o_dbg reason: debug-only port
```

Waived issues never count toward the exit code. They stay in
`connect_report.json` under `waived_issues`, each with the waiver that
matched. A waiver-file entry that matches no issue is warned about on stderr
(`svlens conn: warning: --waiver '<file>': waiver <id or #N> matched no
issue; ...`) and listed under `unused_waivers` and in the Markdown report.
Every entry that matches an issue counts as used, even when an earlier entry
already waived it.

### Convention rules

`--check-convention` runs the built-in `i_` / `o_` / `u_` prefix rules.
`--convention <yaml>` implies `--check-convention` and sets the rules. Only
the prefix rules are on by default (plain `--check-convention`, or a YAML that
sets only prefixes); every other rule runs only when its key is set.
[`examples/styles/lowrisc.yaml`](../examples/styles/lowrisc.yaml) enables
all of them. Unknown keys, wrong value types and invalid regexes are errors
(exit 255).

`clock_pattern`, `reset_pattern`, `parameter_case_pattern` and
`typedef_suffix_pattern` are ECMAScript regexes. A pattern is also refused
when the file is loaded (exit 255, `--convention '<file>': key '<key>' regex
is rejected: longer than 256 characters or a nested-quantifier (ReDoS)
pattern such as (a+)+, (a*)* or (a|b+)+`) when it is longer than 256
characters, or when `std::regex` could take exponential time on a long name:

- a quantifier on a quantified atom: `a++`, `a*+`, `[a-z0-9]++`, `a{1,}+`;
- a group that may match more than once in a row (`(...)+`, `(...)*`,
  `(...){n}`, `(...){n,m}`) whose body can match texts of different lengths
  (`a+`, `a?`, an empty alternative `(a|)`, alternatives such as `(a|aa)` or
  `(a|ab|b)`, a back-reference) or one text in two ways (`(a|a)`,
  `([a-z]|\w)`, `(a{2}|aa)`).

Such a group is accepted when every repetition starts or ends with a
character its varying parts cannot match, such as the `_` in
`^clk(_[a-z0-9]+)*_i?$`.

Known limits of this check: it still accepts chains such as `.*a.*a.*a`
(polynomial time) and two repeating parts side by side inside a separated
group, such as `(_a*a*)+` and `(_[a-z]+[a-z0-9]*)*`, which can still stall
on a long name, so avoid them. It refuses some safe patterns:
`(_[a-z]+|_[0-9]+)*` is refused, so write `(_([a-z]+|[0-9]+))*` instead.

| Key | Value | Rule |
|---|---|---|
| `input_prefix`, `output_prefix`, `instance_prefix` | string | port / instance prefixes (default `i_`, `o_`, `u_`; `""` disables). Nested `input.prefix`, `output.prefix`, `instance.prefix` also work |
| `input_suffix`, `output_suffix`, `inout_suffix` | string | comma-separated suffix alternates, e.g. `"_o,_po"` |
| `clock_pattern`, `reset_pattern`, `parameter_case_pattern`, `typedef_suffix_pattern` | regex | name patterns |
| `active_low_suffix` | string | e.g. `"_n"` |
| `lowercase_port_names`, `reject_digit_only_suffix` | bool | port-name rules |
| `reg_output_suffix` | `"_q"` | `always_ff` registers end in `_q` / `_q<n>` |
| `comb_input_suffix` | `"_d"` | each `<base>_q` register has a `<base>_d` driver |
| `require_sized_literals` | bool | unsized literals other than 0/1 |
| `prohibit_legacy_always` | bool | `always @(...)` instead of `always_ff` / `always_comb` |
| `prohibit_anonymous_enums` | bool | `enum {...} sig;` without a typedef |
| `prohibit_two_state_types` | bool | `bit` / `int` / `byte` / ... variables instead of `logic` |
| `require_named_generate_blocks` | bool | generate `if` / `for` without `: name` |
| `enforce_reset_style` | bool | `always_ff` resets must be active-low `negedge rst_n*` joined with `or`, not `,` |
| `require_unique_case` | bool | `case` without `unique` / `priority` |
| `require_case_default` | bool | `case` without `default:` |
| `prohibit_wildcard_port_connections` | bool | `.*` instance connections |
| `max_line_length` | integer | source-text line length |
| `prohibit_hard_tabs`, `prohibit_trailing_whitespace` | bool | source-text rules |
| `prohibit_multiple_modules_per_file`, `enforce_file_module_match` | bool | file / module naming |

Each `CONVENTION` finding has a `rule_id` in `connect_report.json`, so SARIF
lists every rule separately (`CONN/<rule_id>`). The id is the key above that
enables the rule, with two exceptions: `input_naming` and `output_naming`
cover the prefix-or-suffix contract of input and output ports
(`input_prefix` / `input_suffix`, `output_prefix` / `output_suffix`). A
`--user-rules` finding has the checker's `id`. A waiver `type` and an inline `// svlens: waive <rule_id>`
accept these ids.

### --trace

`--trace <glob>` queries the same graph that produces the connection
report. It prints fan-out and fan-in on stdout, with each hop indented
under its parent. The report lists individual port connections. A trace
can continue through an instance, including a register whose input can
affect its output on a later cycle. This leaves the report and rule
results unchanged. A trace alone cannot establish CDC safety.

To run both analyses on one elaboration, use `svlens all`. For example,

```sh
svlens all -f rtl/filelist.f --top soc_top --conn-trace "*.u_cpu.o_addr" \
  --conn-format json --cdc-format json --cdc-extended-checks -o reports
```

The connection view groups likely clock and reset ports by name with
`--check-clock-reset`. The [CDC analysis](schema/cdc_report.md) follows
clock sources and reset connections to registers and checks crossings
on a separate register graph.

At each instance, both directions follow possible dependencies between
ports. When a bit mapping is complete, the trace intersects the active
slice with it and forwards only the corresponding bits. This works across
fixed slices, repeated or rearranged operands, constant masks and logical
shifts, sign extension, inversion and nested instances with fixed pin
bindings. A control can affect several disjoint result bits. For example,
`sel ? 4'b0101 : 4'b1100` can change bits 3 and 0. The trace keeps both
ranges. Both directions mark selector dependencies with `[control]`.
The JSON `selector_bits` records the affected destination ranges and,
when available, the selector's `source_bit`. An absent source bit means
only the source port is known. A selector does not drive the data input.

The positional analysis requires complete, nonoverlapping writes through
supported assignments. It handles vectors up to 4,096 bits and visits up
to 65,536 segments per output, with a separate design limit of 2^28
segment visits. A cycle, incomplete mapping, bypassed write or exhausted
budget discards the partial mapping. The trace then uses port dependencies.
When only part of a mapping is known, the trace can still bound the input
bits read by an output. For example, a FIFO can forward a whole word while
the consumer tests only its mask. Whole-word register writes, reads and
mux arms can preserve data positions. Addresses, enables and mux selects
can affect multiple positions. A simple block can track sibling writes
independently. Complex blocks can still relate every write to every read.
An incomplete analysis retains extra candidates. Positional evidence
alone cannot establish an SGDC identity path.

Arrays of module instances retain declared indices in port paths. In
[the wrapper example](../bench/conn_arrays/instances/through.sv), trace
`top.s[4].q` with `--depth 1` to follow the low word to `top.v[1].d`.
At `--depth 0` the wrapper's inner array falls outside the requested
hierarchy. Both words remain candidates. The trace appends
`[unverified through top.wrap]` where the input-to-output dependency
inside that wrapper is unknown. The individual port connections on either
side are still visible. Inspect the module or rerun with greater depth
before using a candidate as evidence.

svlens follows every output whose dependency it cannot resolve, including

- one that reads a hierarchical or interface reference, calls a user
  function or task, or has a signal in its cone with no driver in the
  instance;
- one that reads a net a child instance drives through an inout or `ref`
  port, or that a child without a summary drives;
- every output of an instance that contains a gate primitive,
  a checker or an instance of an undefined module
  (`--ignore-unknown-modules`), or that has a non-ANSI port made of several
  signals, such as `.p({a, b})` in its header;
- every output of the instances left once a design-wide work limit for this
  analysis is used up (2^28 64-bit set-union steps).

### --check-synth

`--check-synth` reports `SYNTH_RISK` issues for inferred latches, at two
severities:

- `ERROR`: a register file whose elements are written by a clocked partial
  write (a variable index under a data-dependent condition) and read
  combinationally. Synthesis infers latches for it.
- `WARN`: an `always_comb` signal that is assigned on some branches only (an
  `if` without `else` or a `case` without `default`, and no default
  assignment).

`--fail-on error` therefore counts only the register-file latches.

### Other inputs

- `--expect <yaml>` takes `expected:` and `forbidden:` lists of `from` / `to`
  glob pairs. A file with no rule in either list is an error. A `forbidden`
  rule whose `from` or `to` pattern matches no port can never fail, so it
  prints a warning (`svlens conn: warning: --expect '<file>': 'forbidden'
  entry #N 'from' pattern '...' matched no ports, ...`); the exit code does
  not change.
- `--user-rules <yaml>` registers name checkers; see
  [`user-rules.md`](user-rules.md).

### SGDC connectivity paths

Use `svlens conn --sgdc paths.sgdc` for literal instance paths. Choose
either `--sgdc` or `--expect`. At least one path constraint is required.
The following file also contains a [clock declaration](#sgdc-clock-declarations)
so both analyses can read it.

```text
current_design top
clock -name top.clk -period 8 -edge {0 4}
require_path -from top.u0.o -to top.r0.i
illegal_path -from top.u1.o -to top.r0.i
```

```sh
svlens all --top top --conn-sgdc paths.sgdc --cdc-sgdc paths.sgdc --cdc-extended-checks design.sv
```

Use the same file name for both options to share the parsed constraints.
Standalone `conn` accepts clock, group, reset, `set_case_analysis` and
`quasi_static` declarations alongside the paths and needs no clock. The CDC
stage still requires a clock. Passing a file only to the CDC stage does not
check its paths.

Each path runs from a whole instance output to a whole instance input.
Use absolute dotted names starting at the elaborated top. The checker
follows direct connections and proven copies through intermediate ports.
A scalar pin may bind to a fixed bit of a local packed wire when all uses
of that wire are fixed scalar pin bindings. Other uses or contested lanes
can leave the route uncertain. Keep the SGDC endpoints as whole port names.
A missing required path produces `EXPECT_MISSING`. An observed illegal
path produces `EXPECT_FORBIDDEN`. Both have ERROR severity.

Execution fails with exit code 255 for unknown endpoints, wrong directions,
conflicting or duplicate constraints and unsupported commands. The path
syntax excludes top-level ports, bit selectors, globs, Tcl substitutions
and `-through`. Ambiguous drivers, cycles, conversions and unproven logic
can prevent a structural decision and also return 255. This check does
not establish functional reachability through gates or registers.

## cdc reference

Use `--extended-checks` for [additional structural CDC and RDC checks](cdc-extended-checks.md).
The corresponding option for `svlens all` is `--cdc-extended-checks`.
This opt-in mode checks effective reset roots, gate controls, actual
synchronizer joins, bit-level port dependencies and analysis coverage.
New cautions count with `--strict`. The default rules are unchanged.

Defaults: output directory `./cdc_reports/`, `--format all` (`md`, `json`,
`html`, `sdc`, `waiver`; `--dump-graph` adds a DOT file).

### Terminal output

- The default terminal view lists each VIOLATION and, with `--strict`,
  each CAUTION. Below the ID it shows the known source and destination
  locations and possible FF writes, including reset writes. They can share
  a declaration or come from different branches. Check the conditions in
  the RTL before choosing a line to edit.
- Data-hold findings distinguish the original status from the optional
  periodic result. Named transfers show the contract name, clock model
  and reason. A failing event number counts source and destination edges
  together after reset. An unresolved binding can also identify the YAML
  field and line. If an inconclusive transfer is absent from the detailed
  listing, its diagnostic goes to stderr even without `--strict`.
- A CAUTION with violated, conditional or unproven data-hold also prints
  its ID, rule, endpoints, status and reason to stderr when the detailed
  listing omits it. A declaration that lowers such a finding to INFO
  still prints a warning. Only violated and conditional results count
  as counterexamples. These warnings do not change exit codes.
- With `--strict`, the console groups a `Port_input` caution with open
  `Port_unsync` violations for the same input slice and listed receivers.
  Markdown also groups these records. Ambiguous matches and waived rows
  stay separate. Each record keeps its ID, grade and contribution to the
  exit count. JSON, HTML and waiver templates retain individual rows.
- `-q` / `--quiet` keeps the individual finding lines and a one-line summary.
- `--group-by-source` prints one line per source that contributes to
  the exit code, in JSON `source_groups` order. For example,
  `SOURCE top.cfg_q VIOLATION=8` groups eight crossings. With
  `--strict`, the line also includes `CAUTION=N` and sources with
  only cautions appear. The option works with `-q`. Summary counts,
  report files and exit codes still use individual crossings.
  Use `--cdc-group-by-source` in `svlens all`.
- A run that passes (no VIOLATION) with CAUTIONs open appends
  `N caution(s) not gating (exit 0; use --strict to gate CAUTIONs)` to the
  summary, in both modes, so exit 0 is never mistaken for a clean design.
- `--verbose` adds detailed progress. `-v` is not a verbose alias: it is
  slang's `-v <file>` (library file).

### --sync-stages

`--sync-stages N` (N >= 2, default 2) is the number of synchronizer stages a
recognized flop chain must have. Each recognized chain -- `two_ff`,
`three_ff`, `n_ff`, gray code, FIFO pointer, handshake, pulse and Johnson
counter synchronizers -- reports its counted length as `sync_stages`. A chain
with fewer stages than N becomes a VIOLATION: it keeps a more specific rule it
already had (for example `Ac_cdc02` or `Ac_cdc03`), otherwise it gets
`Ac_cdc01`, and its recommendation starts with `[Ac_cdc01] Synchronizer has K
stages but N are required (--sync-stages N)`. A `sync_cell` crossing (a
registered cell with no flop chain recognized inside it, see below) and
mux-sync data paths have no counted chain and are not gated; a mux-sync
enable must come from a stage at least N deep, so with `--sync-stages 3` the
2nd stage of a chain qualifies no data. The `Ac_cdc12`
quasi-static hint repeats the crossing's `sync_type` and `sync_stages` but
never becomes a VIOLATION; the crossing's own record carries the requirement.

How stages are counted:

- Stage 1 is the capture flop, the flop on the destination clock that
  receives the crossing as data. A source used only as an enable, case
  selector or runtime index does not qualify, even if a second flop
  copies the selected data. Control uses also count toward fanout. The flop can
  take several source registers side by side (`m <= {a, b}`); each is a crossing
  of its own. When the bits of one crossing feed separate chains, the
  shortest recognized chain determines the stage count.
- Stage 2 is a flop on the same clock that the capture flop feeds directly,
  with no logic in between, whose data is the capture flop alone (the
  conditions it is written under, such as an `if` enable or a `case`
  selector, aside) or a word in which each bit copies a flop (`q <= {n, m}`).
  Together they are the recognized pair, and stage 2 does
  not have to be a plain copy: it may be enabled (`if (en) q <= m;`), written
  in `case` items, or take only part of the capture flop (`q <= m[0]`). A
  second flop that can load other data into the same bits
  (`if (c) q <= x; else q <= m;`), has logic of other flops in its word
  (`q <= {m, j ^ k}`) or uses the first stage to enable its own copy
  (`if (m) q <= m;`) cannot
  establish a second stage. Neither can one that picks one of several first-stage
  bits at run time, such as `q <= m[i]` or `if (c) q <= m[1]; else q <= m[0];`.
  The select of a `?:` is data and not a condition, so neither
  `m <= c ? d : 1'b0;` nor `q <= c ? m : 1'b0;` is a stage. With `if` they are.
- A block that writes a variable with `=` and then reads it gets the new value,
  so the variable is no stage for that read: `m = a; q <= m;` is one flop.
- For an asynchronous scalar crossing, one isolated inverter between
  stages 1 and 2 can also qualify. Both stages must load on every edge with
  `<=`, outside a loop and without a reset, enable or explicit delay. Stage 1
  must receive a plain wire and feed only the second stage. The path may include ordinary wire
  aliases and module connections. A second inverter, extra logic, a tap
  or ambiguous driver prevents recognition. The rationale calls out
  inverted polarity and interstage delay. Check polarity and available
  metastability resolution time separately. This exception cannot prove
  protocol equality or generate a stage-equality assertion.
- For a direct pair the capture flop may have readers besides stage 2. Counting goes on,
  but the crossing becomes a VIOLATION with `Ac_cdc05` (data used before the
  synchronizer chain completes; only the second stage may fan out). A reader is
  a flop, logic, an event control or its `iff` condition, a clock gate, a gate
  primitive, or an `output` or `inout` port. An assertion is not one. Two bits
  of stage 2 that load the same bit of stage 1 are two readers. If svlens cannot
  tell, as when a task writes stage 2, the crossing is a CAUTION that says so,
  with `Ac_cdc05` or the rule that it has anyway.
  `--no-check-clock-mux` does not turn this check off; it disables only
  the checks of clock logic with `Ac_cdc05` below.
- From stage 3 on, a flop counts only when it is fed directly by the
  previous stage, with no logic in between, at the same width, the previous
  stage has no other reader, and the flop is a plain copy of it. A plain
  copy means that on every pass through its always block, outside the branch
  its recognized asynchronous reset runs: every bit is written; the last
  write to each bit either copies the same bits of the previous stage
  unchanged (a whole-value copy, or bit by bit from the same positions,
  `q[1] <= d[1]`) or sets a constant; and every bit is copied on some pass.
  So a synchronous reset or clear to a constant in the stage's own writes is
  allowed (`if (clr) q <= '0; else q <= d;`).
- The last write wins: `s3 <= s2; s3[0] <= 1'b0;` is not a stage, and
  neither is `s3 <= s2; s3.a <= 1'b0;` (a write to a packed struct member
  writes that member's bits).
- svlens follows `if`/`else`, `case` items (with their `default`; without
  one, the pass on which no item matches writes nothing, so the flop is not
  a stage), constant conditions, `for` loops with constant start, stop and
  step, and `foreach` loops over fixed ranges (up to 1024 iterations). A loop
  it cannot count, a `break`, `continue`, `return` or `disable`, or a user
  task or function called as a statement makes the flop no stage; system
  tasks such as `$display` do not.
- A flop left out of its recognized asynchronous reset branch still counts
  (it holds only during that reset). A flop left out of a synchronous reset
  or clear branch holds like an enabled flop and does not count.
- Not counted from stage 3 on (the chain ends before them): a flop that reads
  only part of the previous stage (an observer flop on one bit of the
  synchronized value) or follows a stage that also feeds other flops (an edge
  detector's delay flop), an enabled flop, and a flop whose last write
  overrides part of its copy.
- A self-shift register (`q <= {q[N-2:0], d}` or `q[i] <= q[i-1]`) as the
  capture flop counts its N elements only when nothing but the element
  shifted out last is read; the flop after it may then be one element wide.
  An array with one such register per bit (`q[i] <= {q[i][N-2:0], d[i]}`) and
  a flat vector that shifts whole words (`q <= {q[W-1:0], d}` with `2*W` bits)
  count the same way, but the flop after one of these counts only if a net or a
  port carries the last word to it (`wire [W-1:0] last = q[2*W-1:W];`).
  A register whose next value has a name of its own (`assign q_d = {q[N-2:0], d};`
  and `q <= q_d;`) also counts, unless something else reads the first element
  through that name. A deserializer read in parallel or an enabled shift counts 2
  when the pair qualifies. So does a shift register of single bits or packed words
  (`logic [N-1:0][W-1:0]`) that is itself a port; one of the other kinds that is
  a port is a VIOLATION. The first element is stage 1, so another reader of it is
  an `Ac_cdc05` VIOLATION too.
  Behind a capture flop (`m <= d; q <= {q[N-2:0], m};`) it adds N stages, or
  one if it has an enable or if anything reads an element before the last.
  Several flops may read the last element of an enabled shift, unless the enable
  reads an earlier element. An enable from another clock is a VIOLATION of its
  own. XOR/LFSR feedback does not qualify as a direct shift, nor does a register
  with an element that holds its value.

`two_ff` and `three_ff` mean exactly 2 and 3 counted stages; `n_ff` means 4 or
more. With `--sync-stages 3`, every 2-stage synchronizer -- including 2-FF
gray-code and FIFO-pointer syncs, handshake syncs, and a pair whose second
flop is enabled -- becomes a VIOLATION.

### Severity and the CI gate

VIOLATION means the structure alone establishes the defect, so it gates
without `--strict`: no synchronizer (`Ac_cdc01`), a chain shorter than
`--sync-stages`, first-stage fanout or output tap (`Ac_cdc05`), a
combinational clock mux (`Ac_cdc05`), and a foreign FF-generated async
reset reaching a functional flop with no destination-domain reset
synchronizer (`Ac_cdc06`; the stages of a constant-load async-assert /
sync-deassert chain are exempt). CAUTION means safety depends on protocol
or intent the structure cannot prove, so it gates only with `--strict`:
combinational logic before a synchronizer (`Ac_cdc02`), reconvergence
(`Ac_cdc03`), a wide bus without gray code or handshake (`Ac_cdc04`), a
payload that the source is not proven to hold until it is captured
(`Ac_cdc15`), a second stage that may read a bit of the first one twice
(`Ac_cdc05`), and raw-source fanout at an output port (`Port_output`).
`Ac_cdc15` is a VIOLATION, and gates without `--strict`, when the payload
changes at every edge of its clock and the known clock periods leave its enable
no time to arrive.

`Ac_cdc15` comes from a [search of both domains](schema/cdc_report.md#data-hold).
The report says whether the payload can change, with the clock edges that lead
there, or what stopped the search. Replay any counterexample and inspect the
launch and capture enables. If the environment supplies a guarantee, verify
that it excludes the reported input sequence before recording that guarantee.

Recommended CI progression: gate on VIOLATIONs first and track the CAUTION
count (the summary warns when CAUTIONs pass ungated); then fix or waive
the CAUTIONs and switch the gate to `--strict -q`
(`--cdc-strict` in `svlens all`).

<a id="payload-hold-search-limits"></a>

### Periodic data-hold

Use [`--data-hold-periodic`](schema/cdc_report.md#periodic-data-hold)
to recheck data-hold violations at declared primary clock periods.
For `svlens all`, use `--cdc-data-hold-periodic`. This optional diagnostic
assumes continuous, noncoincident edges and digital sampling. It adds
evidence to the report and keeps the original verdict and exit code.

### Direct capture data-hold

Use `--data-hold-direct DEST` to inspect a bus sampled on every
destination edge. Copy the full `dest` path from the CDC JSON. The option
selects [unchecked direct copies](schema/cdc_report.md#direct-capture-data-hold)
on `Ac_cdc04` flop-chain CAUTIONs. A missing match produces a warning.
The structural finding, declarations, waivers and exit status stay unchanged.
With `svlens all`, use `--cdc-data-hold-direct DEST`.

```sh
svlens cdc --top usb_startup -D DIRECT bench/opentitan/hold_usb_startup/usb_startup.sv \
  --sgdc bench/opentitan/hold_usb_startup/clocks.sgdc --data-hold-direct usb_startup.stage1 \
  --data-hold-periodic --data-hold-vcd waves --format json -o out
```

In this [USB startup example](../bench/opentitan/hold_usb_startup/README.md),
the unrestricted trace starts with nine USB edges before the first system
edge. The periodic trace includes earlier system samples. A changing
source alone cannot establish a consumer failure.

### Data delivery

Use [`--data-delivery FILE`](schema/cdc_report.md#data-delivery)
(`--cdc-data-delivery FILE` in `svlens all`) to check the value of a
single outstanding transfer. Each entry in the [YAML file](../bench/data_hold/delivery.yaml)
names the clocks, reset, acceptance and consumption signals, and data words.
The checker samples `sent` when the source accepts a word and compares it
with the updated destination register when the receiver consumes it.

Run this example from the repository root.

```sh
svlens cdc --top staged -G Early=1 bench/data_hold/staged.sv \
  --sgdc bench/data_hold/stale.sgdc --data-delivery bench/data_hold/delivery.yaml \
  --data-hold-periodic --format all -o out
```

Expect exit code 2. The original free-clock data-hold violation remains.
Data-hold passes at the declared 10 ns and 2 ns periods, yet the receiver
can capture 0 after the sender accepts 1. This adds a `Data_delivery`
violation. Inspect `delivery_check.status` in `out/cdc_report.json`.
An unsupported or inconclusive check is a CAUTION and can exit 0.
The YAML `clock_model` controls delivery independently of `--data-hold-periodic`.

For a [bounded take deadline](schema/cdc_report.md#bounded-transfer-progress),
add `progress_allow`, `progress_source_edges` and `progress_dest_edges` to
the same transfer. The extra `Data_progress` row checks continuously
permitted offers. Inspect `progress_check.trace` for a late or missing take.
The [example](../bench/agent_review/progress.yaml) uses four subsequent
source edges and six destination edges. A take on the first destination
edge meeting both thresholds is still on time.

For a conclusive deadline result, `progress_check.liveness` also reports
[eventual consumption](schema/cdc_report.md#eventual-consumption) under
continuous permission with both clocks running. After a miss, inspect the
separate result for a guaranteed late take, a permanently blocked transfer,
a repeatable wait with a possible exit, or an inconclusive search.
For a repeatable wait, [replay the recovery](schema/cdc_report.md#replaying-a-recovery)
from the loop boundary. When present, `recovery.changed_inputs` identifies
the bits to change together on the last recovery edge.

Add `return_ready: ready` to a transfer to check [sender readiness after
a take](schema/cdc_report.md#source-readiness-after-a-take). The separate
`Data_return` row checks for a later ready source edge even if receiver
permission drops. Both clocks must keep running. This field works without
the deadline fields. See the [example](../bench/agent_review/return.yaml).

For an interface with one outstanding word, add `source_offer: offer`
alongside `return_ready: ready` to enable [source handshake checks](schema/cdc_report.md#single-slot-source-handshake).
`Data_ready` checks that an occupied slot cannot advertise space.
`Data_accept` checks acceptance against ready AND offer. Use the
[example contract](../bench/agent_review/source.yaml) only when the
interface requires both properties. For a violated `Data_accept` check,
the [failure modes](schema/cdc_report.md#acceptance-failure-modes)
show which errors can occur first and which require a prior acceptance
error. A search limit can leave this ordering unknown.

### Data-hold search limits

The CDC data-hold check tests whether data stays stable through capture.
Static timing analysis checks the physical hold time separately.
The earlier `--hold-*` and `--cdc-hold-*` spellings remain aliases for
`depth`, `bdd-nodes`, `extra-steps`, `max-steps` and `vcd`. Use one spelling per option.

Choose the limit that stopped the search. These options take a positive
integer through 2147483647. A larger allowance can cost more time and
memory. An exhausted search leaves the data-hold check unproven.

- `--data-hold-depth N` limits the number of clock-edge rounds in temporal
  reachability and startup replay. The default is 4096. Raising it can
  expose longer traces after the checker has built the transition model.
- `--data-hold-bdd-nodes N` limits how many nodes each data-hold binary decision
  diagram (BDD) may contain, including the terminal. The default is
  1048576. Word and auxiliary diagrams retain smaller local limits.
  This count does not bound the process's memory use in bytes.
- `--data-hold-max-steps N` caps the work per search attempt, including
  periodic checks and delivery properties. The default is 16777216.
  A step pays for logic or state operations. A single clock edge can
  cost many steps. Direct diagnostics split this allowance across
  matching senders. A low cap can stop ordinary classification before
  the direct diagnostic becomes eligible.

Use [`--data-hold-vcd DIR`](schema/cdc_report.md#data-hold-waveforms)
to save logical counterexamples. With `svlens all`, use `--cdc-data-hold-vcd`.

To allow up to 8192 rounds and 2097152 nodes per large BDD, add
`--data-hold-depth 8192 --data-hold-bdd-nodes 2097152` to `svlens cdc`. With
`svlens all`, use `--cdc-data-hold-depth` and `--cdc-data-hold-bdd-nodes`.

Use `svlens cdc --data-hold-extra-steps 500000000` with the usual design
arguments for one optional pass on budget-limited data-hold checks.
Only checks still at the step limit
after the default passes share this allowance. Each receives the same
number of search steps, subject to the per-attempt cap. Settled checks keep their verdicts.
By default, the checker can split its retry budget between two passes
when the first half still doubles the initial per-row allowance and
the full share would be below the cap. With `svlens all` use
`--cdc-data-hold-extra-steps` and `--cdc-data-hold-max-steps`.

Check `hold_check.step_limit` in the JSON report. When `budget` equals
`max_steps`, a larger shared pool alone cannot increase that attempt.
For example, `--data-hold-max-steps 33554432 --data-hold-extra-steps 536870912`
lets up to 16 remaining rows use the larger allowance. If a retry also
reports `resource_limit`, address that stop first.

To spend the optional pass on one receiver, copy its complete `dest`
from the JSON report, including any indices, and add these options.

```sh
--data-hold-focus 'top.u_rx.data_q[0]' \
--data-hold-extra-steps 268435456 --data-hold-max-steps 268435456
```

Only the extra pass is restricted. The initial checks and default retries
still cover every eligible crossing. Step-limited checks at this exact
destination share the extra budget equally, with the same per-attempt cap.
Two such checks get at most 134217728 steps each in this example. The
checker warns if no search can run with a larger allowance. The option
requires `--data-hold-extra-steps`. Use `--cdc-data-hold-focus` with
`svlens all`. Direct capture and periodic diagnostics keep their own budgets.

If the report gives `hold_check.clock_replay`, inspect the named FF and
its clock pin in the Evidence tab. When present, the **Clocks** tab
separates the parent and additional clocks from asynchronous controls
and data feeding the driver. Select a register to follow it, or choose
**Show bits** to expand a group. A partial list can omit dependencies.
Check the gate enable, generated clock source or relationship between
active edges against the RTL. Increasing
the search budget cannot establish a missing clock relationship. The
reported candidate rounds do not describe a confirmed data-hold violation.

When an autonomous divider cannot produce a requested edge, distinguish
`parent_depth` from `cycle_without_edge`. Only the depth limit calls for
more parent edges. In `clock_replay.cycle`, `start` counts parent edges
since primary reset release (0 is the initial state). After `period`
more edges, all `state_bits` repeat without the required event. Inspect
**Clocks** to follow the divider inputs. The search remembers at most
4,096 states per requested edge. A repeat blocks this replay under its
reset and mode assumptions. Data-hold remains unproven.

For a confirmed `hold_check.divider_replay`, start at the indicated
reset level. Release it and follow the parent-edge counts in `ticks`
or the VCD `parent_edges` signal. Each count starts at the previous
generated event. An optional `release.parent_edge` counts from primary
reset release and includes the last edge spent in local reset. The
parent clock may pause. Check fixed timing separately.

### Synchronizer and clock-mux cells

- `--sync-cell <module>` (repeatable) and the cdc-config `sync_cells` list
  register a module as a synchronizer cell; the built-in names
  `prim_flop_2sync`, `prim_pulse_sync`, `sync`, `sync_2ff` and `sync_3ff` are
  always registered. Only instances below the top qualify; the top module
  itself never does.
- A registered cell is trusted only when no flop chain is recognized inside
  it. A crossing captured inside such a cell is INFO with
  `sync_type: sync_cell` and is not gated by `--sync-stages`. When the
  cell's flops form a visible chain (the stage rules above), the crossing is
  reported as `two_ff`, `three_ff` or `n_ff` with its `sync_stages`, and
  `--sync-stages` gates it like any other chain: a registered or built-in
  2-flop cell such as `sync_2ff` is a VIOLATION under `--sync-stages 3`.
- `--glitch-free-mux-cell <module>` (repeatable) and the cdc-config
  `glitch_free_mux_cells` list trust instances as glitch-free clock muxes.
  Other clock muxes, such as a run-time `sel ? a : b`, `c[sel]` or an `if` or
  `case` around the assignment of a clock, are `Ac_cdc05` VIOLATIONs. A condition
  fixed at elaboration (for example a parameter select) is not a mux.
- Other logic that drives a flop's clock, such as `clk & en`, is an `Ac_cdc05`
  VIOLATION too, unless it cannot glitch, in whatever way it is written: an
  inversion or logic with constants, an AND with an enable from low-transparent
  latches or negedge flops, or an OR with one from high-transparent latches or
  posedge flops. These latches and flops must run on the same clock, and none
  may have an asynchronous reset, set or load, whatever the name of its pin is.
- A default run checks the logic that drives the clock net itself, or an element
  or a field of it: in an `assign`, a net declaration, a combinational always
  block, or the clock event, as in `posedge (clk & en)`. The report calls that
  clock `(clk&en)`. `posedge ~clk` is the same as `negedge clk`.
- Behind an output of a child module, in a port connection and behind another
  wire, a default run finds only muxes that are written as `sel ? a : b`, or as
  `if` and `else` in an `always_comb` block. `--extended-checks` also finds gates
  there, and latches that pass a clock. Both can miss a `case`, `c[sel]`, an
  `always @*` block, a gate or a mux in a concatenation or an unpacked array
  there. Both miss clock logic in a gate primitive, in a replication such as
  `{2{clk & en}}`, or in a function that an assignment calls.
- `--no-check-clock-mux` turns off all of these checks, of muxes and of gates.

### Input files

`--sdc`, `--sgdc`, `--clock-yaml`, `--waiver`, `--declare` and `--cdc-config` must
exist, be files (not directories) and parse; otherwise the run stops with
exit 255 before compiling. An empty or comment-only file, or a YAML file
that holds only an empty document (`---`, `...`, `~`, `null`), is an error
for `--sgdc`, `--clock-yaml`, `--waiver` and `--declare` (write
`waivers: []` / `declarations: []` to apply nothing); for `--sdc` and
`--cdc-config` it is a warning and the run continues without them. Every
input may come from a pipe or process substitution (`--waiver <(...)`,
`--sdc /dev/stdin`); each is read once.

**Clock YAML** (`--clock-yaml`):

```yaml
clock_sources:
  - name: pll
    outputs:
      - signal: clk_a
        frequency: 200MHz
      - signal: clk_b
        frequency: 100MHz
        relationship: divided
domain_groups:
  async:
    - [clk_a, clk_c]
  related:
    - [clk_a, clk_b]
```

Unknown keys, wrong types and bad frequencies are errors. A file that defines
neither `clock_sources` nor `domain_groups` is an error. Groups match clocks
by source name (the report's `Source` column): a YAML or SDC clock, a
clock-named port, or a clock found only on a flop's event control (`aclk`).
Inferred dividers with the same leaf name use their full paths, such as
`top.a.dq` and `top.b.dq`. For other duplicate names a YAML group takes
the first match. An unmatched name produces a warning and its pairs are
ignored.

When a YAML output and an SDC or SGDC declaration target the same signal,
the declaration supplies the report name. YAML groups can still use the
output name. A primary clock without a period can use the YAML frequency.
Check `Setup_clock` for conflicting periods. Explicit asynchronous pairs
take precedence over related or exclusive pairs.

**cdc-config** (`--cdc-config`): top-level `sync_cells` and
`glitch_free_mux_cells` lists of module names. Any other key is an error.

**Fixed clock modes**. Run each stable mode in its own SDC file. For example,
`set_case_analysis 0 [get_ports scan_en]` fixes one top input while
`set_case_analysis 1 [get_pins u_mux/sel_i]` fixes a single instance input.
Use `set_case_analysis 1 [get_nets u_spi/cpha]` for a one-bit internal
wire or variable. Only exact elaborated paths and literal 0 or 1 are supported.
A port must use its port or pin selector. For SPI, constrain both CPHA and
CPOL if both determine the sampling edge. An invalid target, a malformed
command or a detected conflict discards the case assignments
together and prints a warning. A bounded logic check can detect
contradictory levels on shared drivers. Acceptance does not establish
that all levels can occur together. The JSON field `clock_case_analysis` and
the Markdown report list accepted assumptions. A pin assumption applies
locally. It does not constrain other loads of its parent wire. Run without
these commands too, since a fixed mode cannot establish safe switching,
reset behavior or payload stability.

When both clocks trace to one input and a live selector can change its
polarity, an unsynchronized `Ac_cdc01` violation can include
[`dynamic_phase` evidence](schema/cdc_report.md). Its `steady_edges`
field compares nominal sampling edges with stable controls. Use
`source_controls` and `dest_controls` when present to find which input
or configuration register can change each phase. Check for extra
sampling edges at mode changes. The asynchronous CDC checks still apply.
This evidence is independent of the `Ac_cdc05` clock mux check.

**SDC** (`--sdc`): `create_clock`, `create_generated_clock`,
`set_clock_groups`, `set_case_analysis`, `set_false_path`, `set_max_delay` and
`set_multicycle_path` are read. Other
commands are warned about once, with `file:line`. An unnamed `create_clock`
takes its port or pin name. `;` separators, `;#` comments, a byte-order mark
and backslash continuation are handled. `create_clock` and
`create_generated_clock` targets that match nothing print a warning.
Hierarchy may use `/` or `.`, and indexed generate entries or instance-array
elements (`g_cg[0]/u_cg/clk_o`) resolve; symbolic indices and wildcards are
not checked. SDC timing is context only: it never waives or downgrades a
crossing. A clock-to-clock `set_multicycle_path <cycles> [-setup|-hold]
[-start|-end] -from [get_clocks A] -to [get_clocks B]` is recorded on
matching FF crossings. Setup takes a positive cycle count. Hold also
accepts zero. Each check retains its own explicit `-start` or `-end` in
JSON. An omitted reference remains `unspecified`. Repeated setup or
repeated hold for a pair clears both counts and references as ambiguous.
Pin/port targets, `-through` filters and edge selectors are skipped with
a warning. [Timing review codes](schema/cdc_report.md#crossings)
identify missing checks, mixed references and exception overlaps. Verify
data stability, exception scope and both check edges in STA. CDC
categories and exit policy are unchanged.

For generated clocks, `get_clocks` selects an SDC declaration while
`get_ports` and `get_pins` follow physical paths through transparent wiring.
An invalid ratio, repeated source or ratio option, or unsupported
`-edges`, `-edge_shift` or `-master_clock` leaves the master and period
unresolved and produces a warning.

A generated clock declared with `-divide_by 1` (the default), no
`-multiply_by` and no `-invert` is the same clock as its master -- a gated
or buffered copy -- so transfers between two such copies, or between a copy
and the master, report as gated-clock INFO instead of a related-clock
CAUTION per branch pair. Declare every branch that carries flops: a branch
left undeclared keeps its inferred source and can look asynchronous to its
declared siblings. Declarations are trusted as written; svlens does not
verify the divider, gate or mux structure behind a declared master
relationship, so a wrong declaration can hide a real crossing the same way
a wrong `set_clock_groups` can.

Clock groups and clock-to-clock timing exceptions use the declared clock
name before considering an inferred source of that name. Duplicate
declarations remain ambiguous. Use literal indices in brace lists, for
example `set_clock_groups -asynchronous -group {clk[0]} -group {clk[1]}`.
A selector containing a wildcard or variable cannot establish a group.
Only an unqualified `set_false_path -from [get_clocks A] -to [get_clocks B]`
applies to the entire directed pair. A path filter such as `-through`
limits the exception to a subset of paths.

When multiple wrappers use the same internal clock wire, the clock tree
can trace their input pins and simple aliases back to that wire. A clock
declared on a pin takes precedence there. A shared mux output does not
merge its input clocks or suppress clock-logic checks.
Packed clock connections follow bit positions across different index
ranges, constant slices and concatenations. A child clock port can share
its name with a parent signal while using a different clock.
If SDC groups declare the same pair both asynchronous and exclusive,
asynchronous takes precedence in either order. Extended checks report
the conflict as `Setup_constraint`.

#### SGDC clock declarations

Pass `--sgdc clocks.sgdc` to `svlens cdc` or `--cdc-sgdc clocks.sgdc` to
`svlens all`. Choose either SDC or SGDC. This example uses `--top soc_top`.

```text
current_design soc_top
clock -name soc_top.clk_a -domain CORE -period 10 -edge {0 5} -tag A
clock -name u_cpu/clk_i -domain CORE -period 10 -edge {0 5} -tag CPU
clock -name clk_io -domain IO -period 10 -tag IO_CLK
reset -name soc_top.por_n -value 0 -async
reset -name u_rstmgr/rst_sys_n -value 0 -sync
sg_clock_group -asynchronous -group1 {A CPU} -group2 IO_CLK
set_case_analysis -name u_clkmgr/u_main_cg/en_o -value 1
quasi_static -name soc_top.u_cfg.mode_q
quasi_static -name {u_reg/u_ctrl/* u_otp/hw_cfg_*}
```

Declare at least one `clock -name`. In SpyGlass V-2023.12-SP2
`cdc_verify` experiments, `sync_clock -name clk_a -domain CORE`
did not propagate a clock or change its domain. svlens checks that
the corresponding physical `clock` has that domain and warns on a
missing or mismatched declaration. Only `clock` supplies the domain.
Paths can start at the top or be relative,
with dots or slashes and literal indices. Optional `current_design` must
match `--top`. Periods are positive in ns. The optional edge pair in ns
must satisfy `0 <= rise < fall` and, when given, `fall < period`.

A common explicit domain suppresses a data crossing only when capture
edges, periods and edge pairs match. Matching omissions count as equal.
Different periods, phases or sampling edges leave a related crossing for
review. Clocks without a shared domain stay independent even at equal
periods. Physical sources stay separate in the clock inventory.
Synchronizer stages, gate enables, reconvergence and reset-domain checks
use the same criteria for distinct SGDC clocks. In particular, two different asynchronous resets
can still produce an RDC finding inside a shared domain.

A unique `-tag` supplies the report's source name. An explicit
`sg_clock_group [-asynchronous] -group1 tags -group2 tags` takes precedence
over a shared domain for pairs across the groups. A chain through a
third clock cannot override that exception. Each side accepts one
tag or a brace list. Missing, unknown or overlapping tags cause exit 255.

With `--extended-checks`, `input -name d -clock clk_io` assigns an
external launch clock and `output -name q -clock clk_io` assigns an
external capture clock. Use one whole top port per command and a scalar
top input declared with `clock -name`. The physical name can include the
top prefix, such as `soc_top.clk_io`. Tags, virtual clocks and bit selects
are outside this subset. The external edge is rising. Missing ports,
wrong directions, unresolved clocks and ports without a traced FF domain
produce `Setup_port`. Duplicate declarations cause exit 255.

The check compares the declared clock with first captures and last
drivers even when the port reaches only one internal domain.
`Port_input` lists receivers. An asynchronous unprotected receiver
produces `Port_unsync`, and an isolated chain retains `Port_sync`.
An asynchronous output produces `Port_output`. Related clocks with
different waveforms or edges still require review. The observed
`structural.ports` domains and existing multi-domain checks stay intact.
For a guarded payload copy, the data-hold review also checks whether an
external enable is launched on the receiver's sampling edge. Its value
remains free to change. The proof lists the SGDC input clock it used.
A port declaration alone supplies no data-hold or reset-release guarantee.

`sync_cell -name bridge_a bridge_b -from_clk clk_a -to_clk clk_b`
trusts captures inside the named module types for that clock pair. Use
physical SGDC clock paths, or use `-to_domain` and `-from_domain` for
domain names, or `-to_period` and `-from_period` for periods in ns. Each
line accepts one filter family. The source is optional. Omit both sides
to trust all pairs. Multiple lines add matches. Module names are literal.
An SGDC rule narrows an implicit built-in cell name. An explicit
`--sync-cell` or YAML `sync_cells` entry still covers other pairs.
The SGDC rule takes precedence on matching pairs. Registering the same
module as a glitch-free clock mux never widens the SGDC rule. A match needs
an elaborated receiving FF below the top. The report cites the SGDC line
when the model supplies the synchronization assumption. A visible
`Ac_cdc01` capture still receives direct-copy or payload review. A
data-hold counterexample remains a VIOLATION with its trace. The model
does not prove data-hold or establish a stage count.

An optional `reset -name <signal> -value 0|1 [-async|-sync]` states the asserted
level and optional reset style (default `-async`). The same path syntax applies.
For asynchronous resets, a matching asynchronous edge and an unconditional
constant assignment on assertion are required for each structurally bound
register. Direct aliases preserve polarity and a one-bit inverter reverses it.
An unmatched target or conflicting polarity emits a warning (skipped for
explicit `-sync` resets, which have no asynchronous edge guard). The
[data-hold check](schema/cdc_report.md#data-hold) uses both top-level and
internal SGDC reset declarations (including `-sync` resets) as explicit
assumptions — active during reset, inactive after start — and records every used
internal reset in `hold_check.assumptions`. The proof that a pointer is
Gray-coded also uses top-level or aliased reset declarations.
Use `--verbose` to inspect the number of matched flops per declaration.
When a root and a transparent alias have compatible declarations, a
receiver on the alias counts toward both. A sibling branch counts only
toward the root. Declaring only the alias limits release review under
that declaration to receivers reached through it.
The declaration cannot establish safe release, clock phase or data stability.
With `--extended-checks` the [SGDC review](cdc-extended-checks.md#sgdc-review)
can add violations even without `--strict`.

With `--extended-checks`, `reset_synchronizer -name u_cpu.rst_n -reset por_n -clock CPU -value 0`
models an externally synchronized release. Declare the asynchronous top
input with `reset` and the receiving clock with `clock`. For a packed
reset input, use the same bit in both declarations, such as `por_n[0]`.
Use its physical path or tag. The literal output must be a distinct
transparent alias of the input. Supply its asserted level after
any inversion. Only rising-edge receivers on that clock whose reset
passes through the output get an assumed `Reset_release` INFO. Other
branches and visible logic or faulty chains still need review. An
unmatched declaration produces `Setup_constraint`. Without extended
checks, svlens warns that the model is inactive. No stage count,
timing guarantee or data-hold assumption follows from this model.

An optional `set_case_analysis -name <signal> -value 0|1` fixes a literal 1-bit
port, internal net, or indexed/struct bit to a constant operating-mode level
(for example, opening a root clock gate enable after reset). Active entries
appear in `clock_case_analysis`. Each resolved data-hold result records the
scalar and indexed top input levels used to build the graph, even when
simplification removes the path before the temporal search. Other indexed
and struct assumptions are recorded as the search encounters them. Fixing a crossing's own endpoint cannot
prove that crossing.

An inconclusive transfer can still have a sender that retains every bit
for arbitrary initial values. A `hold_check.source_invariant` proof
checks the actual next-state logic and inactive asynchronous controls.
For selected control-state bits it checks both present values of each
payload bit with the rest unspecified. The proof applies throughout
the fixed mode. Structural warnings remain in the report.

A `hold_check.receiver_invariant` result means a receiver retains
either its earlier value or a constant asynchronous reset value. The
sender and receiver enable may still change. Read the stated reset
history and mode. The checker resolves direct and inverted register
aliases before simplifying the graph. A level on an endpoint cannot
prove its own data-hold through an alias.

The checker validates the mode against the original circuit before folding
signals. If a target is missing, names several bits, aliases a declared
reset, or the checker finds a contradiction with the RTL or another level,
it ignores the entire SGDC mode group. Check stderr for diagnostics or
`Setup_port` with `--extended-checks`. The bounded consistency check may
miss contradictions in complex logic.

An optional `quasi_static -name a b` or `quasi_static -name {a b}` declares
source signals (or `*`/`?` glob patterns, with dots or slashes and optional
top-relative paths) as quasi-static. Each entry is applied as a `quasi-static`
signal declaration (ID `SGDC-QUASI-STATIC-<line>`, or `-<index>` for
lists): matching eligible asynchronous VIOLATION or CAUTION crossings downgrade
to INFO with a `declaration` record resting on designer intent rather than
structural or data-hold proof. When another crossing's data-hold proof
depends on an auxiliary transfer from a declared `quasi_static` register, that
auxiliary dependency is satisfied under the explicit assumption recorded in
`hold_check.assumptions` (a declared `quasi_static` crossing itself is never
claimed `proven`). Non-eligible findings (such as same-domain, reset or
clock-mux rules) are not hidden, and unmatched patterns warn on stderr and
appear in `unused_declarations`.

A bit or terminal part select such as `u_reg.q[2]` or `u_reg.q[7:4]`
can satisfy an auxiliary dependency. The data-hold check uses the RTL index
direction, records the individual bits it relied on and requires every
bit in that dependency to be covered. Partial coverage alone leaves
the patterns unused for that transfer. A selected bit never exempts a
whole-word crossing. The range uses nonnegative 32-bit signed indices.

There is no Tcl evaluation. Other commands produce warnings. No clock,
duplicate targets, wildcards in clock, reset or `set_case_analysis` names, and
unsupported clock, reset, `set_case_analysis` or `quasi_static` options cause
exit 255.
Check `Setup_port` and `Setup_constraint` with `--extended-checks`.

#### Waivers

For `--waiver`, see [`waiver-baselines.md`](waiver-baselines.md#cdc-waiver-format). In short:
`id` and a non-empty `reason` are required, `crossing` (`src -> dst`) and
`pattern` are globs, unknown keys are errors, and waivers that match no
crossing are warned about and listed in `unused_waivers`. `--format waiver`
writes suggested waivers folded by source signal to
`cdc_waiver_template.yaml`: a source with two or more open findings gets one
`"<source> -> *"` suggestion with its finding count, rules, dest domains and
non-open collateral in comments (mixed rules/domains flagged), a lone
finding keeps its exact crossing, and a tight register-bank subtree
(at least 3 sibling sources, 20 open findings, non-open collateral at
most half the open count, never a whole top-level IP) may fold into one
source-side `"<prefix>.* -> *"` suggestion. Empty `reason`s keep the unedited
template from waiving anything. See
[`waiver-baselines.md`](waiver-baselines.md#cdc-waiver-format).

#### Declarations

Pass one YAML file to `--declare` (`--cdc-declare` in `svlens all`).
Each entry in `declarations` needs a unique `id`, a `kind` and a non-empty
`reason`. Unknown keys or kinds are errors. See the
[format and examples](waiver-baselines.md#cdc-declaration-format---declare).

* Signal intent (`quasi-static`, `async-input`, `protocol-assumed`) needs
  a selector. Use `signal` for the source, `pattern` for either endpoint
  or `crossing` for a directed path. A matching asynchronous VIOLATION or
  CAUTION becomes INFO with a `declaration` recording the designer's intent.
  An explicit waiver takes precedence. Open findings suggest a kind only
  if the stated assumption holds. Stale entries warn on stderr and appear
  in `unused_declarations`.
* [`divided-clock`](waiver-baselines.md#divided-clock-phase) matches a divided
  CAUTION before waivers by the exact canonical `source_domain`, `dest_domain`,
  `source_edge` and `dest_edge` in the report. Each edge is `posedge` or
  `negedge`. The `clock_phase` annotation records `offset_ps` as reference
  capture time minus reference launch time in signed integer picoseconds.
  svlens neither infers offsets nor reduces them modulo a period. Severity
  and `--strict` behavior stay unchanged. Stale entries warn on stderr and
  appear separately in `unused_clock_phases`.

### Scope

cdc analyzes only the hierarchy under `--top`. Other modules in the sources
are elaborated, but their flops, clocks and crossings are not reported.

## metrics reference

Defaults: output directory `./metrics_reports`, `--format json`
(`json | md | all`; `both` is an alias of `all`). `metrics_report.md` has a
Baseline Diff section when `--baseline` is given, with a "Baseline warnings"
list when the baseline warnings below apply. `--emit-cones` and
`--emit-raw-graph` detail is written only to `metrics_report.json`; with
`--format md` the tool warns. `-q` prints only the summary lines; the
reports are still written.

### --topk

`--topk N` lists only the N most complex roots in `roots[]`, `cone_detail[]`
and the Markdown roots table (ties broken by `root_kind`, then `root_id`).
`summary` and `analysis` still cover every root. The report records
`options.topk` and `summary.roots_truncated: true`, and it cannot be used as
a `--baseline`.

### --baseline and --fail-on-regression

- Roots are matched by `root_kind` + `root_id`.
- A matched root **regresses** when its `raw_node_count` or `logic_depth_est`
  grows, or when it becomes approximate (exact in the baseline, a lower bound
  now; stdout says `became approximate`). A **new** root regresses when its `raw_node_count` is above 0 (the
  baseline cannot vouch for it). Shrinking and removed roots are
  improvements.
- A root approximate in both runs is compared by lower bounds, so the gate
  cannot prove it unchanged or improved: it regresses when a lower bound
  grows, but a lower bound that drops is not an improvement (the Markdown
  status is `changed`; `regression` and `improvement` are both `false`).
- `--fail-on-regression` (requires `--baseline`) exits 2 when any root
  regresses.
- stdout prints `Baseline comparison: ... vs <path> (N matched, N new, N
  removed roots)` and one line per regressed root (up to 20).
- The baseline may be a file or a pipe: `--baseline <(git show
  origin/main:reports/metrics_report.json)`, or a pipe into
  `--baseline /dev/stdin`. It is checked before compiling.
- These baselines are errors (exit 255): missing, unreadable, empty, not
  JSON, not a metrics report, a device such as `/dev/zero` (or a terminal on
  `/dev/stdin`), a report written with `--topk`, a report of another
  `--top`, a report written with a different `--roots` selection, a report
  written with a different
  `--max-depth`, `--max-for-unroll`, `--lane-min-width` or
  `--no-normalize-bit-lanes` (these change the measured numbers; the message
  names the option), and a report that lists the same (`root_kind`,
  `root_id`) twice (written by 0.3.x; regenerate it).
- A baseline written by another svlens version (its `tool_version`) or in
  another report version is compared with a warning: cone rules can change
  between versions, so a delta can come from the tool. A baseline that does
  not record one of those options (written before svlens recorded them) is
  compared with a warning naming the options it cannot check. Both reports
  keep these warnings: `baseline_diff.warnings` in the JSON (`[]` when there
  are none) and a "Baseline warnings" list in the Markdown.
- Cone semantics changed in v0.4.0; regenerate baselines written by earlier
  versions before gating on them. Roots fed by calls that are not inlined
  (interface subroutines, tasks) now count the signals those bodies read, so
  an older baseline can report regressions (exit 2) on such designs.

### Cone semantics

`svlens help metrics` lists what cones follow and what makes a cone
approximate. Key points:

- `logic_depth_est` counts logic levels; wiring (assigns, port connections,
  selects, concatenations, casts) counts 0, and a mux over N inputs counts
  `ceil(log2 N)`. `--max-depth N` (default 65536) uses the same unit: logic
  more than N levels from the root is cut, and the cut is reported as an
  `unsupported[]` entry of kind `depth_limit`.
- `raw_node_count` counts nodes as written: a `case` of distinct constant
  items is one N-input mux node, while the same mux written as nested `?:` is
  one node per `?:`. `logic_depth_est` and `gate_cost_proxy` are the same for
  both forms.
- Function inlining is capped at 65536 nodes and calls for one outermost
  call and 524288 for the whole design; later calls are not inlined
  (`unsupported[]` kind `inline_budget`). A call that is not inlined depends
  on its arguments and on the signals its body reads.
- A function variable that every path assigns, whole or by parts that
  together cover it, stays exact; bits some path leaves unassigned make the
  root approximate (`function F inlined approximately: it reads F.V before
  writing it`).
- Writes through modports, hierarchical paths and interface subroutines are
  linked to the interface signal they name. Reads through them stay
  approximate, but a constant part or packed-struct field select reads only
  that part.
- Every approximate root is named by at least one `unsupported[]` entry.

## svlens all

`svlens all` compiles once and runs conn, cdc and metrics on the result.

### Options

- `--gui` opens the connectivity and CDC results after the summary is written.
  Use `--conn-gui` or `--cdc-gui` to open just one.
- `--rtl-context` embeds [RTL excerpts](#rtl-excerpts) in both HTML reports.
  Use `--conn-rtl-context` or `--cdc-rtl-context` to include code in just one.
- `--network-json` writes [both networks](#networks-for-scripts). Use
  `--conn-network-json` or `--cdc-network-json` to request one.
- Only `--top`, `-o/--output`, `-q`, `--gui`, `--rtl-context`, `--network-json`,
  `-h/--help` and `--version` are written
  unprefixed. Every other option belongs to one analysis and takes its
  prefix: `--conn-<option>`, `--cdc-<option>`, `--metrics-<option>` (for
  example `--conn-format json`, `--cdc-sdc syn/clocks.sdc`,
  `--metrics-topk 10`; `--cdc-format=json` also works).
- An unprefixed analysis option (`--format`, `--sdc`, `--waiver`, `--topk`,
  `--strict`, ...) is an error that names the prefixed forms. Give conn
  waivers with `--conn-waiver` and CDC waivers with `--cdc-waiver`; the two
  file formats differ.
- cdc's own `--cdc-config` is written as is (`--cdc-cdc-config` also works).
- Not available: `--conn-output`, `--cdc-output`, `--metrics-output` (use
  `-o`), and a `--metrics-format` other than `json`.
- Pass-through slang options (`-I`, `-D`, `--std`, ...) and `-f` / `-F` are
  written as usual.

### Output layout

```text
<root>/                      -o, default ./svlens_reports
  conn/                      conn reports chosen by --conn-format (default all)
  cdc/                       cdc reports chosen by --cdc-format (default all)
  metrics/metrics_report.json
  svlens_summary.json
```

[`svlens_summary.json`](schema/svlens_summary.md) records each analysis's
exit code and status, the source files compiled, and the JSON reports this
run wrote (`null` for a report that was not written).

### Errors and partial failures

Option values, input files (SDC, waivers, clock YAML, cdc-config, conn
`--diff` / `--expect`, metrics baseline), the output root and the compile are
all checked before anything is written. Any such error exits 255 and leaves
the output root as it was, including an earlier run's summary and reports, so
check the exit code before reading `svlens_summary.json`. Every analysis's
options and the output root are checked before any analysis's input files
(conn, then cdc, then metrics), so `--conn-waiver nope.yaml --cdc-format
bogus` reports the invalid `--cdc-format`; `--metrics-format` and the output
root are checked before conn's and cdc's option values (see
[Check order](#check-order)). An analysis that
fails later (for example a report that cannot be written) does not stop the
others; the summary records it with exit code 255, status `error` and the
message in `error`.

Messages from the analyses read `svlens all: error:` / `svlens all:
warning:` with prefixed option names. Each analysis's messages appear when
that analysis finishes, after its console output.

## Product boundary

`svlens` is a **pre-signoff structural analysis** tool. Use it for CI gates,
review support, and early structural/CDC checks. Do not treat the help text
or a clean run as a claim of sign-off equivalence.

## Related docs

- [`install.md`](install.md)
- [`waiver-baselines.md`](waiver-baselines.md)
- [`schema/connect_report.md`](schema/connect_report.md)
- [`schema/cdc_report.md`](schema/cdc_report.md)
- [`schema/metrics_report.md`](schema/metrics_report.md)
- [`schema/svlens_summary.md`](schema/svlens_summary.md)
