# STIL test patterns

Files: `include/rith/stil.hpp`, `src/stil.cpp`. Command: `rith atpg ... --stil out.stil`.

[Back to the index](../README.md) · [Architecture](../architecture.md)

## What it is for

ATPG works on the [full-scan view](../README.md#words-used-on-these-pages): every flop is
an input it can set and an output it can read. A tester cannot do that directly. It
has to **shift** each pattern's flop values in through the scan chains, apply the
inputs, pulse the clock once to **capture**, and shift the result out to compare it.
STIL (IEEE 1450) is the standard file for exactly that sequence, with the expected
value of every output at every compare. Testers, TestMAX (TetraMAX), Tessent and
simulators read it.

```sh
rith --lib cells.lib atpg dc_scan.v --tie rst_n=1 --stil patterns.stil
rith --lib cells.lib atpg dc_scan.v --se scan_en --se-active 1 --tie test_mode=1 --stil patterns.stil
```

The chains come from [chain tracing](chains.md), so the netlist can come from rith's
own [scan insertion](scan.md), Design Compiler, Genus or any other tool.

## The flow

```mermaid
flowchart TD
  S(["Start: rith atpg x.v --stil p.stil"]) --> T[["trace_scan_chains: scan enable found or --se,<br/>--tie inputs held"]]
  T --> H[["run_atpg with held inputs:<br/>scan enable off, every --tie value"]]
  H --> C1{"full scan: every flop on a chain,<br/>rising-edge clock from an input port?"}
  C1 -->|No| X["error: what is missing"] --> EX(["End: error"])
  C1 -->|Yes| P["p = first pattern"]
  P --> PL{"pattern<br/>left?"}
  PL -->|Yes| P1["good-machine simulation:<br/>expected outputs and captured values"]
  P1 --> P2["p = next pattern"] --> PL
  PL -->|No| W[/"write STIL: Signals, SignalGroups, ScanStructures,<br/>Timing, Procedures, MacroDefs, chain test, patterns"/]
  W --> CT[["chain_test_detects on the faults ATPG left"]]
  CT --> SD[["stil_detects on the faults still left"]]
  SD --> R[/"print coverage with the chain test and shifting"/]
  R --> E(["End"])
```

**Held inputs.** During capture the scan enable must be off, and resets and test-mode
pins must sit at their test value. ATPG is told the same (`AtpgConfig::hold`): neither
PODEM nor SAT decides on a held input, and every pattern carries its held values. So
the coverage ATPG reports is the coverage of the patterns as the tester applies them.
Faults that can only show up with scan enable on (on the scan-in paths) are reported
as redundant in capture; shifting the chains tests them.

## What the file says

| Block | Contents |
|---|---|
| `Signals` | every input (`In`) and output (`Out`); scan-in and scan-out ports marked |
| `SignalGroups` | `_pi` (every input, clocks included, as TetraMAX writes it), `_po` (outputs), `_clk`, `_si`, `_so` |
| `ScanStructures` | one `ScanChain` per traced chain: length, ports, `ScanInversion`, cells in shift order (`!` where the data inverts), master clock |
| `Timing` | one 100 ns cycle: inputs at 0 ns (`0 1 Z N`), outputs strobed at 40 ns (`L H T X`), clock pulse 45 to 55 ns |
| `Procedures` | `load_unload`: scan enable on and async resets off, `Shift` with a clock pulse per bit; `capture_<clock>` (`multiclock_capture` with several clocks): force `_pi` with clocks at 0, measure `_po`, then pulse the clocks; `capture`: the same without the pulse |
| `MacroDefs` | `test_setup`: clocks 0, scan enable off, held inputs |
| `Pattern` | the chain test (two flush loads), the reset test if the design has async resets, then per pattern: `load_unload` (previous pattern's expected scan-out, this pattern's scan-in), then `capture` (inputs, expected outputs); a last `load_unload` unloads the final pattern |

### Bit order and inversion

The first character of a scan-in string is shifted first, so after the last shift it
sits in the cell next to scan-out. The first character of a scan-out string is the
cell next to scan-out (it is visible before the first shift). For the cell at position
*k* (0 next to scan-in) of a chain of length *n*, shifted with *L* clocks (the longest
chain):

| | Formula |
|---|---|
| scan-in character *t* | the cell's wanted value, inverted if the path from scan-in to the cell inverts, for *k* = *L* - 1 - *t*; `0` padding when *k* ≥ *n* (it falls out at scan-out) |
| scan-out character *t* | the cell's captured value, inverted if the path from the cell to scan-out inverts, for *k* = *n* - 1 - *t*; `X` padding when *t* ≥ *n* |

## The chain test

Before any ATPG pattern, the file shifts `0011 0011 ...` through every chain, then the
inverse `1100 1100 ...`, with no capture in between. Each unload expects the stream
back, shifted by the chain length and inverted where the chain inverts. The second
load matters on short chains: with one load, a chain of one or two cells would only
ever hold 0s and could not show a stuck-at-0. This does two jobs:

- **A broken chain shows up first**, with its name, before thousands of ATPG
  patterns fail for the same reason.
- **Scan-path faults get detected.** With scan enable held off in capture, faults on
  the scan multiplexers' scan inputs, the scan-in ports, the links between cells and
  the scan enable net look redundant to ATPG. Shifting is exactly what exercises them.

`chain_test_detects()` decides which of the faults ATPG did not detect the chain test
does. It simulates exactly the cycles the file applies (test_setup, the two flush
loads and their unloads) with each fault injected, 63 faults and the good machine at
once, in three-valued logic with every flop unknown at power-up and the next
pattern's scan-in data unknown too. A fault counts only if some scan-out compare
differs from the expected value whatever those unknowns are. `rith atpg --stil`
reports the number and the coverage including them; `--show-chain-left` lists the
faults neither the patterns nor the chain test detect.

### Shifting real patterns (`stil_detects()`)

Some faults only show while real pattern data shifts. The clearest case is a scan
enable pin stuck at its capture value on **one** cell: during every shift that cell
takes its functional D input instead of the scan data. In the flush, D may happen to
equal the stream, so the chain test misses it; across 126 pattern loads it shows. On
DC's s5378 this was 27 of the 32 faults where rith and TetraMAX disagreed.

So `rith atpg --stil` then runs `stil_detects()` on the faults still left: the same
simulation over every cycle of the file (chain test, each pattern's load with its scan
data, the capture with inputs forced and outputs measured, every unload). While
shifting, the inputs keep their last forced value, as on a tester. It prints
`shifting  detects N more`, and those faults are DS in the TetraMAX classes. It costs
one run of the whole file per 63 faults, so it runs only on what the chain test leaves.

**Unknown values trapped by a fault.** Three-valued logic misses one kind of fault: a
scan cell that holds its value unless an enable is on (DC builds these for registers
with a load enable), with its scan enable pin stuck at the capture value. While
shifting, that cell keeps whatever it powered up with, so everything shifted through it
is that value: wrong for either value, but not at the same compare, so three-valued
simulation never counts it. TetraMAX does. So each fault left with unknown flops after
the first load is simulated again with a few of them (up to 5, starting nearest the
scan-in, where unknown values enter the chain) set to every combination of values at
that point, one combination per lane, the others still unknown. It counts as detected
only if every combination is. On DC's I2C master this finds the last fault TetraMAX
has (`dout_reg/SE` SA0) and makes the classes identical; on DC's s9234 it finds 20
more. It costs up to six more runs per such fault (at most 256 faults), and a run
stops as soon as every combination is told apart.

## The reset test

With asynchronous resets (`StilConfig::resets`, filled by `rith atpg` from
`async_inputs`), capture patterns hold them off, so a reset pin stuck off would go
unseen. A reset test follows the chain test: one load puts every reset flop at the
opposite of its reset value (1 for a clear, 0 for a preset), then the `capture`
procedure (no clock pulse) forces the resets on with everything else as in capture,
measures the outputs, and the next unload expects the reset values. `rith atpg` prints
`chain test + reset test + N patterns`. Its credit comes from the same whole-file
simulation (`stil_detects`), in which a clear or preset that is on forces the state at
once, between clock edges too, in three-valued logic (an unknown control makes a 1
unknown).

## Checking it

A STIL file can be internally consistent and still wrong: a cell order reversed, an
inversion lost, a clock left on. So the [tests](tests.md) do what a tester does. They
contain a small STIL interpreter that reads the file (signal groups, procedures with
`C`, `V`, `Shift`, `Call` parameters) and runs it cycle by cycle on the netlist itself.
Shifting goes through the real scan multiplexers with scan enable on, not through the
traced chain model. Every `L`/`H` compare must pass, after each load the flops must
hold exactly the pattern's values (the flush values after the chain test), and
flipping one expected value must give exactly one mismatch.

The same interpreter checks the fault credit, sequentially. Each fault the chain test
claims is injected into the netlist and the whole file is run again from three
different power-up states: at least one compare must fail every time. One in three of
the faults the capture patterns detect is checked the same way. In the two test
netlists the chain test detects 10 of 16 and 8 of 11 of the faults capture leaves.
The whole-file credit is checked the same way, on those faults plus every scan
enable branch: each fault it claims must fail the real file from three power-up
states (every power-up state, on these small netlists), and it must claim everything the chain test does. On `dc_style` with its
`rst_n`, the faults on the clear gates are in that list too: the reset test adds 4 to
what the file detects, and every one of them fails the interpreter, which applies the
clears at once as well. Writing the first check found a real gap: with a single flush load, `test_si1` stuck-at-0
on a two-cell chain was never seen, which is why there are two loads.

The netlists: two hand-made chains in Yosys cells (an inversion inside one chain, an
inverting scan-out, chains of different lengths, a tie-off, a held test-mode pin) and
`dc_style.v` through rith's scan insertion with two chains. Four deliberate bugs in the
writer (each inversion, the padding side, the clock in capture) each make the test
fail. The interpreter found one real bug while this was written: a waveform stays
until it is changed, so the clock left at `P` by the last shift pulsed again in the
first capture cycle.

### Compared with TetraMAX

On the Design Compiler scan netlist of s5378 (160 cells, one chain), the STIL that
TetraMAX X-2025.06 wrote for its own patterns and rith's agree on the chain: the same
160 cells in the same order, the same inversions (TetraMAX marks the QN-stitched cells
with `!`; the cumulative parity matches cell by cell), and the same expected scan-out
for the `0011` flush. The procedure names, the clocks inside `_pi` and the waveform
characters follow TetraMAX's file. TetraMAX also needs `Z` and `N` defined on every
input and `T` on every output even when no pattern uses them.

The next outside check: load rith's file into TestMAX (`set_patterns -external
patterns.stil`, `run_simulation`) or Tessent, which simulate it with their own models
and report any expected value they disagree with.

## Verilog testbench (`testbench.hpp`)

`write_verilog_testbench` (`rith atpg --testbench FILE`, and `NAME_tb.v` from
`rith run` and `save`) writes the same patterns as a self-contained Verilog-2001
testbench. Both writers print one `ScanProgram` (`scan_program()`: the list of
loads and captures with their data), so the testbench and the STIL file cannot
disagree. A simulator then checks rith's expected values against the real netlist
and the library's own cell models, which rith's simulator never sees: a second
opinion, as TetraMAX's `write_testbench` gives for its patterns.

- Cycle timing is the STIL waveform table: inputs at 0 ns, strobe at 40 ns, clock
  pulse 45 to 55 ns, period 100 ns.
- `load_unload` turns scan enable on and the resets off and shifts every chain at
  once (shorter chains padded as in the STIL); the other inputs keep their values.
  `capture` forces every input, strobes every output, then pulses the clocks (not in
  the reset test).
- A mismatch names the step, what was being unloaded, the chain, the shift and the
  cell (counted from scan-out), or the output. The chain test reports on its own
  (`chain test: pass`), and `+chain_only` stops there: the quick check of a new scan
  netlist. `+max_errors=N` limits the messages; `+vcd` dumps waveforms.
- The DUT is connected by port name. For a Verilog netlist the module's declared
  ports are used, so buses connect as buses; otherwise one scalar port per input
  and output, as `write_verilog` writes them.

`tests/sim/check_testbench.sh` simulates it in Icarus Verilog on ISCAS'89 circuits
mapped to `tests/data/tiny.lib` (models in `tests/sim/tiny_cells.v`), with 1 to 16
chains, and on `dc_style.v` with its asynchronous reset. It also checks that the
testbench fails where it should: a cell whose scan-in is tied (the chain test
fails), a changed gate (a pattern fails, the chain test passes) and a flop that
ignores its reset (the reset test fails).

## Known limits

- Full scan only: every flop must be on a traced chain.
- Rising-edge flops only, with clocks straight from input ports (through buffers or
  inverters is fine as long as the flop sees a rising edge). All clocks pulse together
  in capture; that is right for rith's zero-delay model but a tester or STA must still
  check paths between clock domains.
- One capture cycle per pattern (stuck-at). Only the chain test's shifts are counted
  for scan-path faults; the shifts of the ATPG patterns would detect more.
- Asynchronous sets and resets must come from input ports (through buffers or
  inverters) to be held off and tested; one driven by logic is not held, and a pattern
  that turns it on in capture may not match the tester.
