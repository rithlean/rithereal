# Tests and continuous integration

Files: `tests/test_main.cpp`, `tests/data/`, `tests/sim/`, `CMakeLists.txt`, `.github/workflows/ci.yml`

CI also has a `testbench-sim` job: it installs Icarus Verilog, downloads five
ISCAS'89 circuits and runs `tests/sim/check_testbench.sh`, which simulates
`rith atpg --testbench` output on scan netlists and checks it passes on good
netlists and fails on broken ones (see [stil.md](stil.md)).

CI also has a `yosys-roundtrip` job: it installs Yosys and runs
`tests/equiv/ci.sh`, which proves with a formal equivalence check that rith's
netlist readers and writers keep the logic (see below).

[Back to the index](../README.md) · [Architecture](../architecture.md)

## Build targets (`CMakeLists.txt`)

```mermaid
flowchart LR
  SRC["src/*.cpp"] --> CORE["rith_core<br/>static library<br/>C++20 + threads"]
  CORE --> CLI["rith_cli<br/>src/cli/*.cpp"]
  CLI --> RITH["rith<br/>tools/rith_main.cpp"]
  CLI --> T["rith_tests<br/>tests/test_main.cpp"]
  T --> CT["ctest: test 'rith_tests'"]
```

Options: `RITH_WERROR` (warnings are errors) and `RITH_SANITIZE` (address and
undefined-behaviour sanitizers). The test program gets the path of `tests/data` as
`RITH_TEST_DATA`.

## How the test program works

`test_main.cpp` has its own tiny test framework (no outside library). A
`TEST(name)` macro registers a function in a list; `main()` runs them all.
`CHECK(cond)` records a failure without stopping the test, and
`CHECK_THROWS(expr, text)` checks that an error is thrown and its message contains
`text`.

```mermaid
flowchart TD
  S(["Start: main()"]) --> A["failed = 0; t = first registered TEST"]
  A --> L{"test t<br/>left?"}
  L -->|Yes| B["before = failure count"]
  B --> C[["run t: a failed CHECK prints file:line<br/>and the test keeps going"]]
  C --> D{"exception<br/>escaped?"}
  D -->|Yes| D1[/"print 'uncaught exception'"/] --> D2["failure count + 1"] --> F
  D -->|No| F{"failure count<br/>> before?"}
  F -->|Yes| G[/"print '[ FAIL ] name'"/] --> G1["failed = failed + 1"] --> N
  F -->|No| H[/"print '[ pass ] name'"/] --> N
  N["t = next test"] --> L
  L -->|No| P[/"print 'N/M tests passed'"/]
  P --> Q{"failed = 0?"}
  Q -->|Yes| E0(["End: exit 0"])
  Q -->|No| E1(["End: exit 1"])
```

## What is tested

| Area | Tests | Data |
|---|---|---|
| Netlist core and simulation | `c17_structure`, `c17_exhaustive_simulation`, `s27_flops_are_cut` | `c17.bench`, `s27.bench` |
| Readers and writers | `bench_verilog_roundtrip_is_equivalent`, `verilog_writer_is_idempotent`, `yosys_generic_cells`, `verilog_primitives_and_constants`, `verilog_to_bench_roundtrip`, `escaped_identifiers`, `errors_are_reported`, `bench_repeated_output_is_ignored`, `verilog_bench_verilog_keeps_one_clock`, `output_that_is_also_an_input`, `verilog_bus_assigns`, `yosys_async_flops_round_trip` | `yosys_small.v`, `small_ref.bench`, `primitives.v` |
| Equivalence check | `equivalence_finds_a_bug` | |
| Liberty and mapped netlists | `liberty_cells`, `liberty_function_precedence`, `design_compiler_style_netlist`, `liberty_errors` | `tiny.lib`, `dc_style.v`, `dc_style_ref.bench` |
| Fault list and fault simulation | `c17_fault_list`, `fault_simulator_matches_brute_force`, `collapsed_faults_are_really_equivalent`, `c17_reaches_full_coverage`, `random_patterns_and_redundant_fault`, `unobservable_logic_is_left_out`, `multithreaded_fault_simulation_is_deterministic` | |
| SCOAP and COP | `scoap_c17`, `scoap_flops_and_constants`, `cop_matches_exhaustive_probability` | |
| Design view | `design_roundtrip_keeps_cells_and_buses` | |
| Scan insertion | `scan_cells_are_found_by_function`, `scan_insertion_dc_style`, `scan_insertion_clock_domains`, `scan_chain_count_and_balance`, `scan_checks_catch_a_broken_chain`, `scan_outputs` | `scan_domains.v`, `tiny.lib` |
| Test point insertion | `tpi_cop_matches_the_inserted_logic`, `tpi_raises_random_pattern_coverage`, `tpi_skips_dead_logic`, `tpi_fixed_inputs_hold_their_value`, `tpi_design_insertion_keeps_mission_mode` | |
| ATPG | `podem_matches_brute_force_on_benchmarks`, `podem_matches_brute_force_on_random_circuits`, `learned_implications_are_true`, `podem_decides_only_on_inputs_and_traces`, `atpg_flow_on_benchmarks`, `sat_atpg_matches_brute_force`, `pin_fault_list_counts_pins`, `tied_pin_faults_are_tested`, `library_cell_pins`, `fault_classes_split_redundant_and_held`, `podem_extends_a_fixed_cube` (PODEM inside a fixed test finds a test exactly when some fill of it detects the fault), `dynamic_compaction_keeps_coverage` | `c17.bench`, `s27.bench`, 150 (300 for SAT) generated circuits |
| SAT solver | `sat_solver_matches_brute_force` (3000 random formulas), `sat_solver_pigeonhole_is_unsat` | |
| Held inputs and STIL | `atpg_respects_held_inputs`, `stil_patterns_run_on_the_netlist` (a STIL interpreter runs the file cycle by cycle on the netlist, async clears included, also with each credited fault injected; with and without the reset test), `stil_credits_a_trapped_unknown_value` (a hold-enable scan cell whose stuck scan enable traps its power-up value; credited, and the file fails from all 8 power-up states) | Yosys-cell scan netlist in the test, `dc_style.v`, `scan_domains.v` |

Several tests compare a fast method with a slow, obviously correct one: the fault
simulator against brute-force simulation of each fault, COP against exhaustive
probability, collapsed faults against simulation of every member of the class, and
the virtual COP with test points against COP of the netlist with the points really
built, and PODEM and the SAT engine against brute force over every input assignment.

## CI (`.github/workflows/ci.yml`)

On every push and pull request, GitHub Actions builds and tests on four
combinations:

```mermaid
flowchart LR
  P["push or pull request"] --> U1["ubuntu, sanitizers off"]
  P --> U2["ubuntu, sanitizers on"]
  P --> M1["macOS, sanitizers off"]
  P --> M2["macOS, sanitizers on"]
  U1 & U2 & M1 & M2 --> S["configure (Debug, warnings as errors),<br/>build, ctest"]
```

## Round trip proven with Yosys (`tests/equiv/`)

`yosys_roundtrip.sh RITH [--lib LIB] FILE...` checks each file with Yosys
(`equiv_make`, `equiv_simple`, `equiv_induct`, `equiv_status -assert`). Flops are
matched by name, so the proof is in the full-scan view: the logic between ports
and flops must be the same. Every cell gets a model (`+/simcells.v` for Yosys
generic cells, `read_liberty` for library cells; `hierarchy -check` fails on a
black box), and `async2sync` makes a flop that lost or gained an asynchronous
reset differ.

| Input | Steps checked |
|---|---|
| `.bench` | `bench2v.py` (an independent translator) vs `rith convert x.bench a.v`; `a.v` vs `rith convert a.v b.v`; `bench2v.py` vs `rith convert a.v c.bench` |
| structural `.v` | the file vs `rith convert x.v k.v --cells` (the `Design` path scan insertion uses); the file vs `rith convert x.v p.v` (elaborated primitives) |

`synth_tiny.sh` makes the Verilog inputs from RTL: Yosys generic cells, and cells
of `tests/data/tiny.lib` (through `tiny_map.v`, because `tiny.lib` has no timing
for ABC). `ci.sh` downloads ISCAS'85/'89 and six OpenCores designs
(ispras/hdl-benchmarks), synthesizes the designs and runs both checks.
