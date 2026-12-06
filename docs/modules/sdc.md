# SDC input

`include/rith/sdc.hpp`, `src/sdc.cpp`; used by the CLI through `--sdc`, `read_sdc` and `load --sdc`.

## What is read

| Command | What rith does with it |
| --- | --- |
| `create_clock` | `-name`, `-period`, `-waveform` and the source ports. A clock without a source (virtual clock) is kept but not bound to a port. A clock on a pin or net is reported and not used: rith traces clocks back to input ports. |
| `set_case_analysis 0\|1\|zero\|one` | The port is held at that value in every pattern, as with `--tie`. `rise`/`fall` and pins or nets are reported and not used. A later command on the same port wins (with a warning if the value changes). |
| `set_logic_zero`, `set_logic_one` | The same as `set_case_analysis 0/1` (Design Compiler). |
| `set`, `$var`, `set_units -time` | Variables and the time unit. |
| `get_ports`, `get_pins`, `get_nets`, `get_cells`, `get_clocks`, `all_inputs`, `all_outputs`, `all_clocks`, `all_registers`, `current_design`, `list` | Object queries inside `[...]`. `-filter`, `-of_objects` and `-regexp` are reported; names are matched as `*`/`?` wildcards. |
| delays, loads, transitions, exceptions, wire load, operating conditions, ... | Counted as timing-only and skipped quietly. |
| anything else | Skipped, listed once in a warning. |

The syntax is a Tcl subset: `#` comments, backslash line continuation, `;`, braces,
quotes, backslash escapes and `[command]` substitution. `data[0]` without braces is read
as a bus bit, as Design Compiler accepts it. A port pattern without an index names every bit of
a bus (`get_ports data` names `data[0]`, `data[1]`, ...). Unbalanced braces, brackets and quotes
fail with the line they start on.

## How it is applied

- **Held inputs.** `bind_sdc` matches every `set_case_analysis` to the netlist's inputs.
  `--tie` values go on top. A clock (from `create_clock` or because it clocks a flop) is never
  held. ATPG drives the scan enable itself, so a functional SDC that sets it to its active
  value gets a warning.
- **Clocks.** `check_sdc_clocks` compares the SDC clocks with the inputs the flops are really
  clocked by (through buffers and inverters). Scan insertion and ATPG warn about flops on an
  input no `create_clock` names, and about SDC clocks that clock no flop directly.
- **Report.** With `--json`, `result.sdc` holds the files, clocks, held inputs and the counts
  of skipped commands.

The SDC's `set_case_analysis` describes one mode. For ATPG, give the test-mode constraints
(test mode on, resets off); a functional-mode SDC may hold `test_mode` at 0.

Not yet used: generated clocks, clock periods in the STIL timing (the protocol keeps its
100 ns test period), and constraints on internal pins.
