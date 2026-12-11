# rithereal

Open-source design-for-test (DFT) tools in C++: scan insertion, ML-guided test point
insertion, fault simulation and ATPG for gate-level netlists from Design Compiler,
Genus or Yosys, with IEEE-standard outputs for Tessent, TestMAX, Modus and OpenROAD.

**Status: Phase 4 (ATPG), fourth step.** The netlist core, readers and writers, a
multi-threaded stuck-at fault simulator, SCOAP/COP testability analysis, mux-D scan
insertion, scan chain tracing, test point insertion and test generation (PODEM with
SOCRATES-style learning, then SAT for what PODEM aborts) with STIL pattern output work
today. Next: transition faults. The ML-guided test point selector (Phase 3b) is deferred.

## Build

Needs a C++20 compiler (GCC 11+, Clang 14+) and CMake 3.20+. No other dependencies.

```sh
cmake -S . -B build -G Ninja      # or omit -G Ninja to use make
cmake --build build
ctest --test-dir build --output-on-failure
```

Developer options: `-DRITH_SANITIZE=ON` (address and UB sanitizers), `-DRITH_WERROR=ON`,
`-DRITH_PLUGINS=OFF` (static libraries, no plugin loading).

## Use

```sh
build/rith stats   tests/data/s27.bench              # size, depth, gate mix
build/rith convert tests/data/c17.bench c17.v        # BENCH <-> Verilog
build/rith equiv   tests/data/yosys_small.v tests/data/small_ref.bench
build/rith --lib tests/data/tiny.lib stats tests/data/dc_style.v   # library-mapped netlist
build/rith faultsim    tests/data/s27.bench --patterns 10000      # random-pattern fault coverage
build/rith testability tests/data/c17.bench --top 10              # hardest nets (SCOAP and COP)
```

`rith --help` lists the commands and `rith help <command>` every option with its
default. Options go anywhere on the line (`--lib` too), unknown options are errors with a
suggestion, and `--json FILE` writes a machine-readable report of any command.

### Whole flow, scripts and the shell

```sh
build/rith run tests/data/dc_style.v --lib tests/data/tiny.lib --tie rst_n=1 -o out/   # tpi, scan, atpg + STIL
build/rith -f flow.tcl --var design=s9234       # a script of rith commands (Tcl-style syntax)
build/rith shell                                # the same commands, interactively
```

In the shell or a script, `load design.v --lib cells.lib` keeps a design in memory:
`tpi`, `scan` and `atpg` without a file then work on it, `checkpoint`/`restore` try it
several ways, `compare` puts the ATPG runs side by side, `why "net SA0"` explains a
fault, and `save DIR` writes the results.

`run` writes every file (netlists, SPF, DEF, Tessent files, STIL, a JSON report) into
one folder. Scripts support `set`, `$vars`, `foreach`, `source` and every rith command;
see [the command page](docs/modules/cli.md).

`equiv` is a random-simulation check in the full-scan view (flops cut, matched by
name). It finds most real differences fast but is not a formal proof (for one, see
`tests/equiv/yosys_roundtrip.sh`, which uses Yosys). To compare mission
mode of two scanned netlists, or a scanned and an unscanned one, hold the scan enables off
and leave out the scan ports:

```sh
build/rith --lib cells.lib equiv dc_scan.v rith_scan.v --tie SE=0 --ignore SI --ignore SO     --ignore test_si1 --ignore test_so1
```

### Plugins: your own method, rith's flow

A research method (a TPI algorithm, an ATPG fault order or starting patterns, a fault
list, a whole new command) can live in a plugin: a shared library rith loads at run
time. rith then does the rest (netlist reading, insertion with library cells, checks,
fault simulation, ATPG, STIL, JSON, `compare`).

```sh
build/rith --plugin build/plugins/rith_example_plugin.so plugins     # list what it adds
build/rith --plugin build/plugins/rith_example_plugin.so tpi s9234.bench -method observe-cop -points 8
build/rith --plugin build/plugins/rith_example_plugin.so atpg s9234.bench -heuristic hardest-first
```

How to write one: [docs/modules/plugins.md](docs/modules/plugins.md).

### Existing scan chains

```sh
build/rith --lib cells.lib chains dc_scan.v --cells   # chains already in a DC/Genus netlist
```

Traces the chains by simulating shift mode, so it sees through buffers, inverters, lockup
latches and DC's non-scan shift-register segments. On 19 DC-inserted SAED32 netlists (up to
17,055 scan cells) the chain lengths match TetraMAX's DRC trace exactly. See
[docs/modules/chains.md](docs/modules/chains.md).

### Scan insertion

```sh
build/rith --lib tests/data/tiny.lib scan tests/data/scan_domains.v -o scanned.v \
    --chains 4 --def scan.def --stil scan.spf --tessent scan --report scan.rpt
```

- Each flop cell is matched to a scan cell from the same library **by Boolean function**,
  not by name: with scan enable off, the scan cell must behave exactly like the original
  (same next state, clock, set/reset and every output the instance uses). Scan pins come
  from the Liberty `signal_type` or common names (SI/SE, SCD/SCE, TI/TE) and are confirmed
  from `next_state`, so active-low scan enables work too. Among matches the closest name
  wins (`DFFX1` becomes `SDFFX1`).
- Flops are grouped into clock domains by the input port that clocks them (traced through
  buffers and inverters) and the active edge, so chains never need lockup latches. Each
  domain is cut into balanced chains; `--chains N` sets the total, `--max-length L` caps
  the length.
- Chains are stitched through the Q outputs (QN when a cell has no Q; inversions are tracked)
  to new ports `test_si<n>`, `test_so<n>` and `test_se`. Flops that already are scan cells
  are restitched. Flops with gated or generated clocks, or with no scan version in the
  library, are left off and listed with the reason.
- The netlist is written back with its original cell names, ports, buses and `assign`s.
- Two checks run by default: **mission mode** (scan enable off, the new design matches the
  old one on every output and flop next state) and **shift** (random data shifted in reaches
  every flop in order and comes out after exactly the chain length). Both are simulations,
  not formal proofs.
- Outputs: DEF `SCANCHAINS` for placement-aware reordering (OpenROAD, Innovus; a full
  Sky130 run through OpenROAD is in [flows/sky130](flows/sky130/README.md)), a STIL 1.0
  protocol, a Tessent dofile and test procedure file, and a text report. The STIL and Tessent
  files are untested against the commercial tools so far.

### Test point insertion

```sh
build/rith tpi design.bench --points 32                 # choose points, report coverage before/after
build/rith --lib cells.lib tpi mapped.v --points 32 -o tp.v   # insert them with library cells
build/rith --lib cells.lib scan tp.v -o scanned.v       # then put the new flops on chains
```

- Three kinds of point: **observe** (a new flop captures the net), **control-0** and
  **control-1** (the net's consumers see it forced to 0 or 1 when the test enable `tp_en`
  and the point's own control flop are both 1). Output ports keep the original net, so
  with `tp_en = 0` the design behaves exactly as before; this is checked by simulation
  after insertion.
- Selection is greedy. Each round, candidates are shortlisted by cheap scores, then each
  is re-scored exactly with a COP pass that includes it. The cost is the expected number of
  faults still undetected after N random patterns, over logic that some output or flop can
  see. Every 4 points a fault simulation re-aims the cost at the nets whose faults really
  escape, since COP alone misjudges reconvergent fanout (`--cop-only` turns this off).
- Coverage is reported with random patterns over the original logic's uncollapsed faults,
  so before and after count the same faults.
- In mapped netlists, control points use AND2/OR2 cells, or NAND2 and INV when the library
  has no AND2/OR2, and the flops are the library's plain D flop.

On ISCAS benchmarks (4 threads), random-pattern stuck-at coverage with 32,768 patterns, at most 32 points (fewer when another
point would not help):

| Circuit | Points | Before | After | Selection time |
|---|---|---|---|---|
| c2670 | 5 | 84.10% | 96.40% | 0.1 s |
| c7552 | 20 | 95.54% | 98.84% | 0.4 s |
| s9234 | 32 | 88.08% | 94.22% | 2.4 s |
| s13207 | 11 | 97.64% | 98.86% | 0.5 s |
| s15850 | 32 | 93.51% | 97.44% | 2.0 s |
| s38417 | 32 | 95.97% | 97.42% | 4.5 s |
| s38584 | 32 | 94.95% | 97.20% | 3.8 s |

### Test generation (ATPG)

```sh
build/rith atpg design.bench -o patterns.txt          # PODEM with dynamic compaction, SAT, then compaction
build/rith atpg design.bench --trace "n12 SA0"        # every PODEM step for one fault
build/rith atpg design.bench --plain                  # plain PODEM, without the SOCRATES additions
build/rith atpg design.bench --no-sat                 # no SAT stage (--sat-conflicts N sets its limit)
build/rith atpg design.v --lib cells.lib --faults pins   # faults on cell pins, TetraMAX classes and test coverage
build/rith --lib cells.lib atpg scanned.v --tie rst_n=1 --stil patterns.stil   # tester patterns
build/rith --lib cells.lib atpg scanned.v --stil p.stil --testbench p_tb.v      # + Verilog testbench
build/rith --lib cells.lib atpg scanned.v --sdc design.sdc --stil p.stil        # clocks and held inputs from SDC
```

`--sdc FILE` (any command; `read_sdc` in scripts, `load --sdc` for the session) reads the
constraints a synthesis flow already has, such as Design Compiler's `write_sdc` output:
`create_clock` names the clock ports, and `set_case_analysis` (or `set_logic_zero/one`) holds
inputs like `--tie`, with `--tie` winning where both are given. Scan insertion and ATPG warn
where the SDC clocks and the flops' clocks differ. Timing-only commands (delays, loads,
exceptions) are skipped; any other command is skipped with a warning. See
[docs/modules/sdc.md](docs/modules/sdc.md).

With `--stil`, the scan chains are traced from the netlist (any tool's scan insertion),
ATPG holds scan enable off and every `--tie` input at its value, and the patterns are
written as STIL (IEEE 1450): a chain test (flush) first, then for each pattern
`load_unload` shifts it in while the previous response shifts out, and `capture` forces
the inputs, measures the outputs and pulses the clocks. Faults on the scan paths, which
capture cannot see, are credited to the chain test by a three-valued sequential fault
simulation of its cycles. A STIL interpreter in the tests runs the file cycle by cycle on the netlist,
through the real scan multiplexers, and every compare must pass. See
[docs/modules/stil.md](docs/modules/stil.md).

With `--testbench`, the same patterns are also written as a Verilog testbench, for an
independent sign-off check in any simulator with the library's own cell models:

```sh
iverilog -o tb.vvp p_tb.v scanned.v cells.v && vvp tb.vvp           # Icarus
vcs -full64 p_tb.v scanned.v -v cells.v -R                           # VCS
```

It applies exactly the STIL file's cycles (chain test, reset test, then each pattern's
load, capture and unload), names the step, chain and cell of every mismatch, and ends
with `PASS` or `FAIL`. `+chain_only` stops after the chain test. CI simulates it in
Icarus on ISCAS'89 circuits with one to sixteen chains (`tests/sim/check_testbench.sh`).

- Random patterns go first and are kept only when they are the first to detect a fault.
  PODEM (Goel, 1981) then targets each fault still undetected: decisions only on inputs and
  scan cells, three-valued good and faulty machine implication, SCOAP-guided backtrace,
  D-frontier with an X-path check. Each fault ends **detected**, **redundant** (the search
  was exhausted, which proves no test exists) or **aborted** (backtrack limit, default 1000).
- On top of PODEM, three ideas from SOCRATES (Schulz, Trischler and Sarfert, 1988) prune the
  search: **static learning** (contrapositive implications found once per netlist), and
  **static and dynamic unique sensitization** (the side inputs of every gate the fault
  effect must pass through need non-controlling values). These necessary assignments are
  closed under direct and learned implications; a conflict proves the fault redundant
  without searching, or forces an early backtrack.
- **Dynamic compaction**: each new test is grown with more faults, found by PODEM inside
  its don't-care bits, before X fill (s38417: 1,047 patterns down to 152). Every test is
  fault-simulated and must detect each fault it was built for, and the final set is
  compacted by reverse-order fault simulation.
- Correctness is checked against brute force: on every fault of c17, s27 and 150 random
  circuits with every gate type, PODEM with no backtrack limit must say detected exactly
  when some input assignment detects the fault, and its test cube must detect it whatever
  the don't-cares are set to. The choices the paper leaves open are listed in
  `include/rith/atpg.hpp`.
- Faults PODEM aborts go to a SAT solver (Larrabee, 1992): good and faulty machine as
  clauses, the fault excited, and active-path variables that carry the difference to an
  output or flop. Unsatisfiable is a proof of redundancy; satisfiable gives a test. The
  solver is rith's own small CDCL solver (no outside library), checked against brute force
  on random formulas, and the SAT verdicts are checked against brute force like PODEM's.

Collapsed faults left **aborted** after each engine (efficiency is detected plus proved
redundant over all uncollapsed faults). Backtrack limit 1000, SAT limit 10,000 conflicts
per fault, 4 threads:

| Circuit | Faults | Plain PODEM | + SOCRATES | + SAT | Efficiency | Time |
|---|---|---|---|---|---|---|
| c432 | 524 | n/a | 3 | 0 | 100.00% | 0.01 s |
| c1355 | 1,574 | n/a | 8 | 0 | 100.00% | 0.1 s |
| c2670 | 2,747 | 49 | 29 | 0 | 100.00% | 0.4 s |
| c7552 | 7,550 | 79 | 56 | 0 | 100.00% | 0.8 s |
| s9234 | 6,927 | 230 | 49 | 0 | 100.00% | 1.5 s |
| s38417 | 31,180 | 62 | 9 | 0 | 100.00% | 0.9 s |
| b15 | 21,848 | n/a | 567 | 0 | 100.00% | 52 s |
| b17 | 76,491 | 2,331 | 1,491 | 0 | 100.00% | 172 s |
| b18 | 264,085 | n/a | 881 | 0 | 100.00% | 237 s |
| b19 | 533,276 | 6,525 | 2,559 | 0 | 100.00% | 775 s |

The "+ SOCRATES" column is what reached SAT, i.e. aborted by PODEM and not detected by a later pattern. Every ISCAS'85, ISCAS'89 and ITC'99 circuit now ends with no aborted fault.

## What is supported now

| Area | Supported | Not yet |
| --- | --- | --- |
| BENCH | ISCAS'85/'89 style, plus `MUX`, `CONST0`, `CONST1` | |
| Verilog in | One flat module; gate primitives; Yosys generic cells (`$_AND_`, `$_MUX_`, `$_DFF_P_`, and async set/reset flops `$_DFF_PN0_`, `$_DFFSR_PNN_`, ...); Liberty-mapped cells from DC, Genus or a PDK (`--lib`), including scan flops, multi-output cells and either clock edge; `assign` of nets, buses, part-selects, `{concatenations}`, `~` and multi-bit constants; escaped names; ANSI and non-ANSI headers; Yosys attributes skipped | Hierarchy, expressions in `assign` (`a & b`), functional latches (Liberty latches are modelled as transparent, as for lockup latches, with a warning), integrated clock gates; Yosys enable and sync-reset flops (`$_DFFE_*`, `$_SDFF_*`) |
| Round trip | Proven with a Yosys formal equivalence check on every pull request: ISCAS'85/'89 `.bench` to Verilog and back, and OpenCores designs synthesized by Yosys, both as generic cells and as library cells (`tests/equiv/`, CI job `yosys-roundtrip`) | |
| Verilog out | Flat structural Verilog with the original library cells, ports, buses and `assign`s (`rith scan`, `rith convert --cells`, `Design`); or generic primitives with `rith_dff`, `rith_dffrs` (async clear/preset) and `rith_mux2` (`convert`) | Hierarchy |
| Core | Flat gate graph, CSR fanin/fanout, levelization, loop and driver checks | |
| Simulation | 64-pattern bit-parallel, full-scan view | |
| Faults | Single stuck-at on stems and fanout branches; equivalence collapsing; faults in unobservable logic counted separately | Transition faults, dominance collapsing |
| Fault simulation | Parallel-pattern single-fault propagation, event-driven, fault dropping, multi-threaded; checked against brute force | |
| ATPG | Stuck-at, full scan: random phase, PODEM with SCOAP backtrace and X-path check, SOCRATES static learning and unique sensitization, SAT for aborted faults, redundancy proofs, dynamic and reverse-order compaction, cell-pin fault lists with TetraMAX-style classes and test coverage, plain-text and STIL patterns (full scan, held inputs, chain test with scan-path fault credit), decision trace | FAN multiple backtrace, falling-edge capture, transition faults, sequential ATPG |
| Testability | SCOAP CC0/CC1/CO and COP probability/observability, full-scan view | |
| Test points | Observe, control-0, control-1; greedy COP selection re-aimed by fault simulation; insertion with library cells, mission-mode check | ML-guided selection (Phase 3b), timing-aware placement of points |
| Scan insertion | Mux-D scan on library cells; function-based scan cell matching; clock-domain and edge grouping; balanced chains; restitching existing scan cells; DEF SCANCHAINS, STIL, Tessent outputs; mission-mode and shift checks | Lockup latches for mixed-clock chains, test-mode control of gated clocks and of async set/reset driven by logic, LSSD and clocked scan, compression |

A 500k-gate netlist parses and levelizes in under a second on one core. Fault simulation of
a 50k-gate random circuit (133k collapsed faults, 4,096 patterns) takes about 6 s on 4 cores. The Sky130 HD library (428 cells, 12.8 MB) parses in 0.15 s, and 404 of its cells map cleanly; the rest are latches and clock gates. All 21 of its non-scan flops (set, reset, enable, either edge) find their scan version by function, for example `dfxtp_2` to `sdfxtp_2` and `edfxtp_1` to `sedfxtp_1`.

## Layout

How the code works, with block diagrams and a flowchart per module: [docs/](docs/README.md).

```
include/rith/   public headers (netlist, eval, sim, io, design, liberty, fault, testability, scan, tpi, atpg, plugin)
src/            library sources
tools/          the `rith` command
plugins/        example plugin (TPI method, ATPG heuristics, fault list, command)
tests/          tests and test netlists (ISCAS c17, s27, Yosys-style sample)
```

## Roadmap

1. **Phase 0, foundations (done):** netlist core, BENCH/Verilog I/O, Liberty cell mapping for DC/Genus netlists.
2. **Phase 1 (done):** stuck-at fault list, bit-parallel fault simulator, SCOAP/COP.
3. **Phase 2 (done):** scan insertion and stitching; DEF `SCANCHAINS`, STIL and Tessent outputs.
4. **Phase 3:** test point insertion. 3a (done): the classic COP and fault-sim guided baseline.
   3b (deferred): a graph neural network trained on fault-simulation labels, measured against 3a.
5. **Phase 4 (now):** ATPG. PODEM (done), SOCRATES learning (done), SAT fallback (done), STIL patterns (done), then
   transition faults. Release v1.0.

## License

Apache-2.0 (see `SPDX-License-Identifier` headers; add the full `LICENSE` text when the repository is created).
