# Faults and fault simulation

Files: `include/rith/fault.hpp`, `src/fault.cpp`

[Back to the index](../README.md) · [Architecture](../architecture.md)

## What it is for

This module answers: "if the chip had a defect here, would these test patterns
notice?" It has three parts:

1. `build_fault_list()` lists every single stuck-at fault and merges the ones that
   can never be told apart (collapsing).
2. `FaultSimulator` runs blocks of 64 patterns and marks which faults each block
   detects, using several threads.
3. `run_random_patterns()` feeds the simulator random patterns until coverage stops
   improving.

## Where faults sit

A `Fault` is `{gate, pin, stuck_at_one}`.

- `pin == kOutputPin` (-1): a **stem** fault on the gate's output net.
- `pin >= 0`: a **branch** fault on one input pin of the gate. Branch faults are
  only made where the driving net goes to two or more places (counting primary
  outputs). With a single consumer, the branch is the same wire as the stem.

```mermaid
flowchart LR
  A["gate a"] -->|"stem a: SA0, SA1"| S(("fan-out<br/>point"))
  S -->|"branch: b.in0 SA0, SA1"| B["gate b"]
  S -->|"branch: c.in1 SA0, SA1"| C["gate c"]
```

## `build_fault_list()`

```mermaid
flowchart TD
  S(["Start: build_fault_list(nl, collapse)<br/>or build_pin_fault_list(nl, pins, collapse)"]) --> A0{"netlist<br/>finalized?"}
  A0 -->|No| X["throw NetlistError"] --> EX(["End: error"])
  A0 -->|Yes| B["count consumers of each net<br/>(fan-outs + primary outputs)"]
  B --> C["mark live gates: walk back from every output<br/>and every flop D input, stop at sources"]
  C --> D["g = first gate"]
  D --> DL{"gate g<br/>left?"}
  DL -->|Yes| D1{"constant?"}
  D1 -->|Yes| DN["g = next gate"]
  D1 -->|No| D2{"live?"}
  D2 -->|No| D3["unused = unused + 2"] --> DN
  D2 -->|Yes| D4["add stem faults g SA0, g SA1"] --> DN
  DN --> DL
  DL -->|No| P["for every input pin whose driver has 2+ consumers<br/>and is not a constant: add branch SA0, SA1<br/>(or count 2 unused if the consumer is dead)"]
  P --> Q{"pins list<br/>given?"}
  Q -->|"No: every fault counts once"| U
  Q -->|"Yes: pin fault list"| Q1["weight of every fault = 0; take each pin:<br/>clock pin: kept apart; async pin: unmodeled;<br/>tied pin: tied + one fault at the other value;<br/>else +1 on its branch or stem SA0 and SA1"]
  Q1 --> U{"collapse?"}
  U -->|Yes| V["union-find: join equivalent input and output<br/>faults of every gate (table below)"]
  U -->|No| W
  V --> W["class weight = sum of its members' weights"]
  W --> Y["keep one representative per class with weight > 0<br/>(the earliest member)"]
  Y --> Z[/"return FaultList: faults, weights,<br/>uncollapsed, unused, tied, unmodeled"/]
  Z --> E(["End"])
```

**Live** means some output or flop can see the gate. Faults in dead logic (and on
nets like clock and reset ports, which feed nothing in the scan view) can never be
detected, so they are counted separately as `unused` instead of lowering coverage.

## Pin fault lists (`build_pin_fault_list()`, `rith atpg --faults pins`)

Commercial tools (TetraMAX, Tessent) put faults on **cell pins and ports only**. A
library cell such as `AO22` becomes several gates in rith, and `build_fault_list`
puts faults on the nets between them too, so rith counted 6,420 faults on DC's s5378
where TetraMAX counts 5,402. A pin fault list counts the same faults TetraMAX does.

`elaborate` records every cell pin and port as a `CellPin`:

| Pin | Fault site in the gate model |
|---|---|
| output pin, port | the stem of its net |
| input pin the cell's function reads once | that gate's input pin (a branch fault where the net fans out, else the driver's stem) |
| input pin read more than once (a MUX select, a scan flop's SE) | a buffer `<instance>/<pin>` that `elaborate` adds, so the pin is one fault site |
| pin on a constant (tie cell, `1'b0`) | stuck at the tied value: none, counted as **tied** (untestable). Stuck at the other value: a fault on the constant's stem, or on the pin's branch if the constant fans out, since a broken tie-off is a real defect |
| clock pin, clock port | none: kept in `clock_pins` |
| async set/reset pin | the input of the `$clear` / `$preset` gate it feeds, like any other input pin |
| a pin no function of the cell reads, and a port that only reaches one | none: counted as **unmodeled** |

For a `.bench` netlist, `gate_pins` makes every gate a cell: an output pin, one input
pin per fanin, and the ports. c17 then has 25 pins and 50 faults.

Collapsing runs over the whole fault list as usual, then each class's weight is the
number of pin faults in it; classes with none are dropped. So a pin fault that is
equivalent to an internal fault still collapses with it. The test
`pin_fault_list_counts_pins` checks on 60 random circuits that the weighted collapsed
list detects exactly as many pin faults as the uncollapsed one, over every input.

### Which faults are equivalent

For each gate, an input fault and an output fault that always give the same wrong
output are joined. "Input fault" means the branch fault if there is one, else the
driver's stem fault.

| Gate | Joined |
|---|---|
| AND | any input SA0 = output SA0 |
| NAND | any input SA0 = output SA1 |
| OR | any input SA1 = output SA1 |
| NOR | any input SA1 = output SA0 |
| BUF | input SA0 = output SA0, input SA1 = output SA1 |
| NOT | input SA0 = output SA1, input SA1 = output SA0 |
| XOR, XNOR, MUX, DFF | nothing (no structural equivalence) |

The union-find always keeps the smaller index as the class leader, so the result is
the same on every run.

## `FaultSimulator`

The method is **parallel-pattern single-fault propagation (PPSFP)**: for one block of
64 patterns, simulate the good circuit once, then for each fault simulate only the
part of the circuit the fault changes.

### `simulate_block()`

```mermaid
flowchart TD
  S(["Start: simulate_block(pi, state, valid)"]) --> B[["good_ = simulate(netlist, pi, state)"]]
  B --> C["each worker's faulty copy = good_"]
  C --> D["todo = indices of undetected faults"]
  D --> E1["start min(threads, todo / 256 + 1) workers"]
  E1 --> W1{"worker: chunk of 256<br/>left in todo?"}
  W1 -->|Yes| W2["take the next chunk (atomic counter)"]
  W2 --> W3{"fault k left<br/>in the chunk?"}
  W3 -->|Yes| W4[["mask[k] = detect_mask(fault k) AND valid"]]
  W4 --> W5["k = next fault in the chunk"] --> W3
  W3 -->|No| W1
  W1 -->|No| G["join the threads"]
  G --> H["k = first fault in todo"]
  H --> HL{"fault k<br/>left?"}
  HL -->|Yes| H1{"mask[k]<br/>non-zero?"}
  H1 -->|Yes| H2["status = Detected;<br/>first pattern = patterns so far + lowest set bit;<br/>count it and its weight"]
  H1 -->|No| HN["k = next"]
  H2 --> HN
  HN --> HL
  HL -->|No| I["patterns = patterns + number of valid bits"]
  I --> R[/"return number newly detected"/]
  R --> E(["End"])
```

Detected faults are not simulated again (fault dropping), so later blocks get faster.

### `detect_mask()`: does this block see this fault?

```mermaid
flowchart TD
  S(["Start: detect_mask(worker, fault)"]) --> B["stuck = all ones for SA1, all zeros for SA0"]
  B --> C{"stem fault?"}
  C -->|Yes| D{"good value equals<br/>stuck in every pattern?"}
  D -->|Yes| N["mask = 0: never activated"]
  D -->|No| P1[["mask = propagate(gate, stuck)"]]
  C -->|"No: branch on pin p"| F{"gate is<br/>a Dff?"}
  F -->|Yes| F1["mask = good value on D XOR stuck<br/>(the D pin is observed)"]
  F -->|No| G["re-evaluate the gate with pin p = stuck"]
  G --> H{"output<br/>changed?"}
  H -->|No| N
  H -->|Yes| P2[["mask = propagate(gate, new output)"]]
  N & P1 & F1 & P2 --> R[/"return mask"/]
  R --> E(["End"])
```

### `propagate()`: event-driven, level by level

```mermaid
flowchart TD
  S(["Start: propagate(start, value)"]) --> B["faulty[start] = value; remember start;<br/>detected = 0"]
  B --> C{"start<br/>observed?"}
  C -->|Yes| C1["detected = value XOR good[start]"] --> D
  C -->|No| D["queue start's fan-outs that are not sources,<br/>each in the bucket of its level"]
  D --> L0["lvl = level(start) + 1"]
  L0 --> L{"gates queued and<br/>lvl <= depth?"}
  L -->|Yes| F{"gate h left in<br/>bucket lvl?"}
  F -->|Yes| G["take h; v = eval_gate(h) on faulty values"]
  G --> H{"v equals<br/>good[h]?"}
  H -->|"Yes: effect died here"| F
  H -->|No| I["faulty[h] = v; remember h"]
  I --> J{"h<br/>observed?"}
  J -->|Yes| J1["detected = detected OR (v XOR good[h])"] --> K
  J -->|No| K["queue h's fan-outs"]
  K --> F
  F -->|No| LN["clear bucket; lvl = lvl + 1"] --> L
  L -->|No| M["reset every remembered gate to its good value"]
  M --> R[/"return detected"/]
  R --> E(["End"])
```

"Observed" means a primary output or a flop's D input. Flops are not evaluated as
gates; their D pin is an observation point. Each thread has its own `Worker`
scratch space (faulty values, queue flags, level buckets), so threads never share
writable memory.

## `run_random_patterns()`

```mermaid
flowchart TD
  S(["Start: run_random_patterns(sim, max, seed, patience, fixed)"]) --> B["random generator from seed; quiet = 0"]
  B --> C{"patterns < max, faults left,<br/>and (patience = 0 or quiet < patience)?"}
  C -->|Yes| D["random words for every input and flop;<br/>hold 'fixed' inputs at their value"]
  D --> F["valid = all 64 bits, or fewer for the last block"]
  F --> G[["n = simulate_block(...)"]]
  G --> H{"n > 0?"}
  H -->|Yes| H1["quiet = 0"] --> C
  H -->|No| H2["quiet = quiet + 1"] --> C
  C -->|No| Z[/"return patterns, detected, coverage"/]
  Z --> E(["End"])
```

`patience = 0` means "never stop early". Coverage is reported two ways: over the
collapsed list (`coverage`) and weighted by class size (`coverage_uncollapsed`).

`describe()` prints a fault for people, for example `n12 SA0` for a stem or
`n12 -> U5.in1 SA1` for a branch.
