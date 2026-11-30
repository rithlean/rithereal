# The `rith` command

Files: `tools/rith_main.cpp` (just calls `rith::cli::main`), `include/rith/cli.hpp`,
`src/cli/` (library `rith_cli`)

[Back to the index](../README.md) · [Architecture](../architecture.md)

## What it is for

`rith` is the program people run. It reads the command line (or a script), loads the
files, calls the library functions described on the other pages, prints the results
and, on request, writes them as JSON. It holds no DFT logic of its own.

| File | Holds |
|---|---|
| `src/cli/args.cpp` | option parsing, help text, "did you mean", the command registry |
| `src/cli/json.cpp` | `Json`: ordered JSON values, writer and parser (reports) |
| `src/cli/session.cpp` | `Session` (output, libraries, the current report, `run_command`) and `main` |
| `src/cli/script.cpp` | the script language (`rith -f`) and the interactive shell (`rith shell`) |
| `src/cli/commands.cpp` | the built-in commands, and the shared tpi / scan / atpg pieces |
| `src/cli/flow.cpp` | `rith run` and its step registry |
| `src/cli/workspace.cpp` | the loaded design: `load`, `checkpoint`, `restore`, `faults`, `coverage`, `why`, `compare`, `save` |

| Command | Does | Main library calls |
|---|---|---|
| `stats <netlist>` | size, depth, gate mix | `read_netlist_file` |
| `convert <in> <out>` | BENCH to Verilog or back | `read_netlist_file`, `write_netlist_file` |
| `equiv <a> <b>` | random equivalence check, optionally with inputs held (`--tie`) and ports left out (`--ignore`) | `compare_by_simulation` |
| `chains <netlist>` | trace the scan chains already in a netlist | `trace_scan_chains` |
| `faultsim <netlist>` | random-pattern stuck-at coverage | `build_fault_list`, `FaultSimulator`, `run_random_patterns` |
| `testability <netlist>` | hardest nets by SCOAP/COP | `compute_scoap`, `compute_cop` |
| `scan <netlist.v> -o out.v` | scan insertion | `insert_scan`, `verify_mission_mode`, `verify_shift`, the writers |
| `tpi <netlist>` | test point selection and insertion | `select_test_points`, `random_coverage`, `insert_test_points` or `apply_test_points` |
| `atpg <netlist>` | stuck-at test generation | `run_atpg`, `write_patterns`, `trace_scan_chains` and `write_stil_patterns` with `--stil`, or `Podem::generate` with `--trace` |
| `run <netlist>` | the whole flow: tpi, scan, atpg + STIL, one output folder | the steps above |

## The command line

```
rith <command> <files> [options]          one command
rith -f flow.tcl [--var NAME=VALUE ...]    a script
rith shell                                 interactive, same commands as a script
rith help <command>  /  rith <command> --help
```

* **Options go anywhere** after the program name, before or after the files, as
  `--name value` or `--name=value`. The old form `rith --lib x.lib stats f.v` still works.
* **Global options**, accepted by every command: `--lib FILE` (repeatable; the cells are
  merged), `--json FILE` (`-` prints only the JSON), `--quiet`/`-q`, `--help`/`-h`.
* **Unknown options are errors** (before this they were silently ignored), with a
  suggestion: `unknown option '--pionts' for 'rith tpi' (did you mean --points?)`.
  Numbers are checked (`--points expects a whole number, got 'many'`). A value given
  twice: the last one wins.
* **Exit codes**: 0 ok, 1 failed (an error, or a check such as mission mode failed),
  2 bad command line.
* **Help is generated** from each command's option list, so it cannot drift from the
  code. `rith --help` lists the commands; `rith help atpg` lists every option with its
  default.

```mermaid
flowchart TD
  A(["rith::cli::main(args)"]) --> B{"first words"}
  B -->|"--version, --help, help CMD"| H(["print, exit 0"])
  B -->|"-f FILE (+ --var, --keep-going, --lib, --json)"| S["Session::run_script"]
  B -->|"shell"| SH["Session::run_shell(stdin)"]
  B -->|"a command name"| C["Session::run_command(name + global options + the rest)"]
  B -->|"anything else"| U(["error with a suggestion, exit 2"])
  C --> P["parse_args: the command's options + global options;<br/>positional count checked"]
  P -->|UsageError| U2(["error, exit 2"])
  P --> L["libraries: script ones + --lib (each file read once, cached)"]
  L --> R["CommandSpec::run(session, args)<br/>prints text, fills session.result()"]
  R --> J["--json: write the report (also on failure, with the error)"]
  J --> Z(["exit code"])
  R -.->|exception| X["print 'error: ...', code 1"] --> J
```

## JSON reports

`--json FILE` writes, next to the normal text:

```json
{
  "rith_version": "0.0.1",
  "command": "atpg",
  "args": ["s27.bench", "--json", "-"],
  "exit_code": 0,
  "libraries": [],
  "warnings": [],
  "files": [],
  "result": { "design": "s27", "detected": 32, "coverage_pct": 100, ... }
}
```

`result` holds the same numbers the text prints, under stable names (percentages end
in `_pct`, times in `_s`), and the full lists the text cuts short (every undetected or
aborted fault, every chain cell). With `-f flow.tcl --json all.json` the file holds
every command's report, in order. `rith run` always writes `NAME_report.json` in its
output folder.

## Scripts (`rith -f flow.tcl`) and the shell (`rith shell`)

A script is a list of rith commands, in a small Tcl-style language so it reads like
a Tessent dofile or a DC script:

```tcl
# flow.tcl: run with  rith -f flow.tcl --var design=s9234
read_liberty private/saed32lvt_ff.lib
set out private/$design
tpi  $out.v --points 16 -o ${out}_tp.v
scan ${out}_tp.v -o ${out}_scan.v --chains 4 \
     --stil ${out}.spf --tessent $out
atpg ${out}_scan.v --stil ${out}.stil --tie RSTB=1 --json ${out}_atpg.json
foreach c {s5378 s9234 s13207} {
  atpg circuits/iscas89/$c.bench -q --json results/$c.json
}
```

| Supported | |
|---|---|
| commands | one per line, or several separated by `;`; `#` comments; `\` at the end of a line continues it |
| words | `"quotes"` group and substitute; `{braces}` group literally and nest |
| variables | `$name`, `${name}`, `$env(NAME)`; `--var NAME=VALUE` on the command line; `$script_dir` |
| built-ins | `set`, `puts`, `source` (relative to the calling script if not found), `foreach`, `cd`, `read_liberty`, `help`, `exit ?code?` |
| everything else | the rith commands with their usual options |

Not supported, on purpose for now: `[command substitution]`, `expr`, `if`/`while`, `proc`
(each gives a clear error). A failing command stops the script with
`error: flow.tcl:5: 'scan' failed (exit code 1)` and that exit code; `--keep-going`
runs the rest and returns the first failure.

`rith shell` reads the same language from the terminal (prompt `rith> `, a continuation
prompt while braces or quotes are open). A failed command does not end the shell;
`exit` does. There is no line editing yet; `rlwrap rith shell` adds history and arrow
keys. Each command still reads its files from disk: the shell does not keep a design in
memory unless you `load` it (next section).

## The loaded design: `load`, `checkpoint`, `compare`

In the shell or a script, `load` reads a design once and keeps it in memory. After it,
`tpi`, `scan` and `atpg` **without a file** work on that design, one after another, and
write nothing until `save`. Options may also be written EDA style with one dash
(`-points 8` is `--points 8`).

```
rith> load s5378.v --lib saed32.lib     # libraries stay for the session
rith> checkpoint base
rith> tpi -points 8
rith> scan -chains 4
rith> atpg
rith> coverage                          # the last atpg, without running again
rith> faults aborted                    # one fault class (--max N)
rith> why "n437 SA0"                    # its status, SCOAP, and the PODEM trace
rith> restore base                      # try another way on the same design
rith> scan -chains 4 ; atpg
rith> compare                           # one row per atpg run in this session
rith> save out/s5378                    # netlist, SPF, DEF, Tessent, STIL, .pat, runs
```

`compare` on s9234 (tiny.lib cells), three ways from one `load`:

```
  #  state                                        points chains  coverage    +chain patterns aborted     time
  1  s9234 > tpi 8 points > scan 4 chains              8      4    89.25%    95.21%      454       0    1.03s
  2  s9234 > tpi 16 points > scan 4 chains            16      4    89.63%    95.70%      414       0    0.71s
  3  s9234 > scan 4 chains                             0      4    88.59%    94.37%      468       0    1.54s
```

| Command | Does |
|---|---|
| `load <netlist>` | read the design (Verilog with `--lib` keeps the cells; `.bench` is basic gates); makes checkpoint `loaded` |
| `status` | the steps done so far, test points, chains, last coverage, checkpoints |
| `checkpoint [NAME]` / `restore NAME` | remember the design (with its chains and ATPG results) / go back to it |
| `tpi`, `scan`, `atpg` (no file) | the step on the loaded design, same options as the file commands |
| `faults [detected\|redundant\|aborted]` | counts, or one class of the last atpg |
| `coverage` | the last atpg's coverage, with the chain test |
| `why "FAULT"` | why a fault is hard: last status, SCOAP of its net, PODEM trace |
| `compare` | every atpg run in this session, side by side |
| `save [DIR]` | write the design and its results |

These are rith's own commands rather than copies of another tool's: the point of
`checkpoint`, `compare` and `why` is trying methods and understanding results, which is
what a research flow needs. The state is a `FlowState`, the same object `rith run`
uses, so flow steps added with `register_flow_step` (and later Python bindings) see the
same loaded design.

## `rith run`: the whole flow

```
rith run design.v --lib cells.lib --chains 4 --tie RSTB=1 -o out/design
```

Runs the steps `tpi,scan,atpg` (choose with `--steps`) on one netlist kept in memory and
writes every file into the `-o` folder (default `NAME_rith`): `NAME_tp.v`,
`NAME_scan.v`, `NAME_scan.spf`, `NAME_scan.def`, `NAME_tessent.dofile/.testproc`,
`NAME_scan.rpt`, `NAME.stil`, `NAME.pat`, `NAME_report.json`. The options are the ones
of the standalone commands (`--points`, `--chains`, `--backtracks`, `--tie`, ...), except
`--tp-patterns` for the TPI pattern budget. `--points 0` skips test points.

```mermaid
flowchart TD
  A(["run NAME --steps tpi,scan,atpg"]) --> B{"Verilog and --lib?"}
  B -->|"yes: design mode"| D["read the Design (cells kept)"]
  B -->|"no: netlist mode"| N["read the netlist (basic gates)"]
  D & N --> T["tpi: select_test_points, before/after fault sim;<br/>design mode: insert with cells, mission mode with tp_en = 0"]
  T --> S["scan (design mode only): insert_scan, mission mode + shift checks,<br/>netlist, SPF, DEF, Tessent files, report"]
  S --> G["atpg: chains from the scan step (or traced), scan enable held off;<br/>patterns, STIL with chain test, chain-test credit"]
  G --> R["summary; NAME_report.json"]
  T & S -.->|"a check failed"| F(["stop, exit 1"])
```

## Extension points

The plugin API builds on these: see [plugins.md](plugins.md) for TPI methods, ATPG
heuristics and fault lists loaded from a shared library (`--plugin`, `plugin FILE`).

Commands and flow steps are entries in registries, not branches in `main`:

* `register_command(CommandSpec)`: name, positional arguments, options
  (`OptionSpec`), help text, examples and a `run(Session&, const Args&)` function.
  Parsing, `--help`, `--json`, scripts and the shell work for it with no other change.
* `register_flow_step(FlowStep)`: a named step with its own options and a
  `run(Session&, FlowState&)` that reads and edits the design or netlist in
  `FlowState`. `rith run --steps mytpi,scan,atpg` then uses it, and `rith help run`
  lists its options. A test registers a step this way.

A plugin adds commands and steps through `plugin::Registry::add_command` and
`add_flow_step`, which refuse a name that is already taken.

## `faultsim`

```mermaid
flowchart TD
  A(["faultsim"]) --> B["load netlist; read --patterns (10000), --seed (1), --show-undetected (0)"]
  B --> C["build_fault_list (collapsed)"]
  C --> D["FaultSimulator, run_random_patterns"]
  D --> E["print faults, patterns (and whether it stopped early),<br/>detected, coverage (collapsed and uncollapsed), time"]
  E --> F["list up to N undetected faults with describe()"]
```

## `testability`

```mermaid
flowchart TD
  A(["testability"]) --> B["load netlist; --top (20)"]
  B --> C["compute_scoap and compute_cop"]
  C --> D["for each net that is not a constant"]
  D --> E{"SCOAP co impossible?"}
  E -->|yes| F["count as unobservable"]
  E -->|no| G["rank by min(COP detect SA0, detect SA1)"]
  F & G --> D
  D -->|done| H["sort, print the N hardest with CC0, CC1, CO, P(1), P(obs), P(detect)"]
```

## `scan`

```mermaid
flowchart TD
  A(["scan"]) --> B{"--lib given and -o given?"}
  B -->|no| X["error"]
  B -->|yes| C["ScanConfig from --chains, --max-length, --se, --si-prefix, --so-prefix"]
  C --> D["read_verilog_design; elaborate = before"]
  D --> E["insert_scan (edits the design)"]
  E --> F["print flops scanned, replaced, already scan, left off (with reasons); chains"]
  F --> G{"--no-verify?"}
  G -->|no| H["elaborate = after;<br/>verify_mission_mode and verify_shift;<br/>status 1 if either fails"]
  G -->|yes| I
  H --> I["write_verilog_design to -o"]
  I --> J["if asked: --def, --stil, --tessent (dofile + testproc), --report"]
  J --> Z(["exit status"])
```

## `tpi`

```mermaid
flowchart TD
  A(["tpi"]) --> B{"--lib given and input is .v / .vg / .sv?"}
  B -->|yes| C["Design mode: read Design, elaborate;<br/>allowed = gates whose name is a real net in the Design"]
  B -->|no| D["Netlist mode: load netlist"]
  C & D --> E["TpiConfig: --points (16), --patterns (32768),<br/>--observe-only / --control-only, --cop-only, --seed"]
  E --> F["select_test_points; print each point and the cost after it"]
  F --> G["random_coverage before and after; print both"]
  G --> H{"-o given?"}
  H -->|no| Z(["exit 0"])
  H -->|"yes, Design mode"| I["insert_test_points (with --enable, --clock);<br/>verify_mission_mode with tp_en held at 0;<br/>write_verilog_design"]
  H -->|"yes, Netlist mode"| J["apply_test_points; write_netlist_file"]
  I --> Z2(["exit 0 if mission mode unchanged, else 1"])
  J --> Z
```

## `atpg`

```mermaid
flowchart TD
  A(["atpg"]) --> B["load netlist; print reader warnings"]
  B --> C{"--trace FAULT?"}
  C -->|yes| D["find the fault by its describe() name;<br/>Podem::generate with trace;<br/>print the steps"] --> Z0(["exit 0"])
  C -->|no| E["AtpgConfig: --backtracks (1000), --random (0),<br/>--merge (200), --merge-backtracks (20),<br/>--seed, --no-compact, --plain,<br/>--sat-conflicts (10000), --no-sat, --tie (held inputs)"]
  E --> ES{"--stil?"}
  ES -->|yes| ET["trace the chains (--se, --se-active);<br/>hold scan enable off"] --> F
  ES -->|no| F
  F["run_atpg; print faults, detected, redundant, aborted,<br/>what SAT solved, coverage, efficiency, patterns, time"]
  F --> G["--show-aborted N lists aborted faults;<br/>--faults pins adds TetraMAX classes and test coverage;<br/>-o writes the patterns"]
  G --> GS["--stil: write_stil_patterns with instance names;<br/>chain_test_detects on the faults left: count, coverage with it,<br/>--show-chain-left lists the rest"]
  GS --> Z(["exit 0, or 1 if run_atpg reported an internal error"])
```

In Design mode points are only allowed on nets that exist in the Verilog, not on the
internal gates that elaboration made inside a cell, so they can be inserted with real
cells.
