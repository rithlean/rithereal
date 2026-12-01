# Test point insertion (TPI)

Files: `include/rith/tpi.hpp`, `src/tpi.cpp`

[Back to the index](../README.md) · [Architecture](../architecture.md)

## What it is for

Some faults are very hard to detect with random patterns: a net that is almost
always 1, or a net whose changes almost never reach an output. A **test point** is a
little extra logic that fixes that during test, and does nothing in mission mode.

| Kind | Added hardware | Effect during test (`tp_en` = 1) |
|---|---|---|
| Observe | a new flop that captures the net | faults behind the net become visible at that flop |
| Control-0 | `net AND NOT(tp_en AND ctl)` | consumers see the net forced to 0 when the point's flop `ctl` holds 1 |
| Control-1 | `net OR (tp_en AND ctl)` | consumers see the net forced to 1 when `ctl` holds 1 |

`ctl` is a new flop that just holds the value scanned into it. `tp_en` is a new input
that is 0 in mission mode. Primary outputs keep reading the *original* net, so with
`tp_en = 0` the design behaves exactly as before.

```mermaid
flowchart LR
  subgraph C1["Control-1 point on net n"]
    N1["n"] --> OR1["OR"]
    EN1["tp_en"] --> AND1["AND"]
    CTL1["ctl flop<br/>(D = Q)"] --> AND1
    AND1 --> OR1
    OR1 --> CON1["consumers of n"]
    N1 --> PO1["primary output<br/>(unchanged)"]
  end
  subgraph OB["Observe point on net m"]
    M["m"] --> OBF["new flop:<br/>captured in scan"]
    M --> CON2["consumers of m (unchanged)"]
  end
```

The module has three jobs:

1. **Choose** points on a `Netlist` (`select_test_points`), the classic baseline.
2. **Measure** coverage with and without them (`apply_test_points`, `random_coverage`).
3. **Insert** them into a mapped `Design` with real library cells (`insert_test_points`).

## COP with test points (`cop_full`)

The selector needs to know how a test point would change COP numbers without really
building it. `cop_full` is the [COP](testability.md) calculation with test points
applied virtually. Each control point is active with probability `kQ = 0.5`.

It keeps three values per net:

- `p1`: chance the original net is 1;
- `seen`: chance its consumers see 1 (after a control point, if any);
- `obs`: chance a change on the original net is observed.

```mermaid
flowchart TD
  S(["Start: cop_full(nl, points)"]) --> B["mark each net: observe / control-0 / control-1"]
  B --> C["g = first gate in topo_order"]
  C --> CL{"gate g<br/>left?"}
  CL -->|Yes| C1["p1[g] from the fan-ins' 'seen' values<br/>(same rules as COP)"]
  C1 --> C2{"control point<br/>on g?"}
  C2 -->|control-0| C3["seen = p1 x (1 - kQ)"]
  C2 -->|control-1| C4["seen = p1 + (1 - p1) x kQ"]
  C2 -->|none| C5["seen = p1"]
  C3 & C4 & C5 --> CN["g = next gate"] --> CL
  CL -->|No| D["start values: outputs and observe points see the raw net,<br/>flop D inputs see the controlled net"]
  D --> F["g = last gate in topo_order"]
  F --> FL{"gate g<br/>left?"}
  FL -->|Yes| F1["obs[g]: seen directly by an output or observe point,<br/>or through the control gate (blocked with chance kQ)"]
  F1 --> F2["spread obs to g's fan-ins with the usual<br/>side-input rules, using 'seen' values"]
  F2 --> FN["g = previous gate"] --> FL
  FL -->|No| Z[/"return p1, seen, obs per net"/]
  Z --> E(["End"])
```

## The cost the selector minimises

For each stem fault the chance one random pattern detects it is
`pd = p1 × obs` (SA0) or `(1 − p1) × obs` (SA1). After `N` patterns the chance it is
still undetected is `(1 − pd)^N`. The cost is the sum of that over all target nets:
the **expected number of faults that escape** `N` random patterns.

```mermaid
flowchart TD
  S(["Start: cost_of(nl, cop, N, targets)"]) --> A["sum = 0; g = first gate"]
  A --> L{"gate g<br/>left?"}
  L -->|Yes| B{"g is a target<br/>and not a constant?"}
  B -->|Yes| C["pd0 = p1 x obs; pd1 = (1 - p1) x obs"]
  C --> D["sum = sum + (1 - pd0)^N + (1 - pd1)^N"]
  D --> N["g = next gate"]
  B -->|No| N
  N --> L
  L -->|No| R[/"return sum (expected escapes)"/]
  R --> E(["End"])
```

`escape()` computes `(1 − pd)^N` as `exp(N × log1p(−pd))` so tiny probabilities do not
round to zero.

## Choosing points (`select_test_points`)

A greedy loop: each round, find the single best point to add, add it, repeat.

```mermaid
flowchart TD
  S(["Start: select_test_points(nl, cfg)"]) --> B["live = gates some output or flop sees; targets = live;<br/>eligible = live nets that are not inputs, constants, clocks,<br/>and are allowed by the mask"]
  B --> R0[["refine(): fault-simulate with no points;<br/>targets = nets with an undetected fault"]]
  R0 --> D[["cur = cop_full(points so far); record the cost"]]
  D --> L{"points <<br/>max_points?"}
  L -->|No| Z[/"return points and cost after each"/]
  L -->|Yes| SC["cheap score for every eligible net and kind"]
  SC --> T["shortlist the best: half observe,<br/>a quarter each control-0 and control-1"]
  T --> U{"shortlist<br/>empty?"}
  U -->|Yes| Z
  U -->|No| V[["exact cost of cop_full(points + candidate)<br/>for each candidate, in parallel"]]
  V --> W{"best candidate removes at least<br/>min_gain expected escapes?"}
  W -->|No| Z
  W -->|Yes| X["add the best candidate"]
  X --> Y{"points a multiple<br/>of refine_every?"}
  Y -->|Yes| R1[["refine(): fault-simulate with the points so far;<br/>retarget to nets whose faults still escape"]] --> D
  Y -->|No| D
  Z --> E(["End"])
```

**Cheap scores** (quick guesses used only to build the shortlist):

- *Observe at g*: the escapes g would lose if fully observed, plus half of each
  fan-in's escapes scaled by how poorly that fan-in is observed now.
- *Control-0 at g*: the escapes of g's gate consumers × chance g is 1 now (forcing 0
  helps most when the net is usually 1).
- *Control-1 at g*: the same × chance g is 0 now.

**Why refine?** COP treats signals as independent, which is wrong where a signal
splits and later rejoins. It can then aim points at nets whose faults are in fact
already detected. Every 4 points, a real fault simulation (`random_coverage`) shows
which nets really have escaping faults, and the cost is aimed only at those.
`--cop-only` (`refine_every = 0`) turns this off.

## Building test points as gates (`apply_test_points`)

Used to measure coverage, and by `rith tpi -o` on a BENCH netlist.

```mermaid
flowchart TD
  S(["Start: apply_test_points(nl, points, enable)"]) --> B{"two control points<br/>on one net?"}
  B -->|Yes| X["throw NetlistError"] --> EX(["End: error"])
  B -->|No| C["name a control net rith_tp_c(k) per control point"]
  C --> D["copy every gate; a fan-in on a controlled net<br/>reads rith_tp_c(k) instead"]
  D --> F["add the enable input<br/>(or a Const1 'rith_tp_en' if no name)"]
  F --> K["k = first point"]
  K --> KL{"point k<br/>left?"}
  KL -->|Yes| G{"kind?"}
  G -->|observe| G1["Dff rith_tp_obs(k) with D = net"]
  G -->|control| G2["Dff rith_tp_ctl(k) with D = its own Q;<br/>g = NAND(en, ctl) for control-0, AND(en, ctl) for control-1;<br/>rith_tp_c(k) = AND(net, g) or OR(net, g)"]
  G1 & G2 --> KN["k = next point"] --> KL
  KL -->|No| H["outputs keep the original nets;<br/>finalize()"]
  H --> Z[/"return the new Netlist"/]
  Z --> E(["End"])
```

New flops use the clock of the first clocked flop in the netlist.

## Measuring coverage (`random_coverage`)

```mermaid
flowchart TD
  S(["Start: random_coverage(original, points, N)"]) --> A{"any points?"}
  A -->|Yes| A1[["nl = apply_test_points(original, points)"]]
  A -->|No| A2["nl = original"]
  A1 & A2 --> C["fault list of the ORIGINAL netlist, uncollapsed;<br/>map each fault to the same-named gate in nl"]
  C --> D["hold the enable input at 1"]
  D --> F[["run_random_patterns for N patterns (no early stop)"]]
  F --> G["note the original net of each undetected fault, once"]
  G --> Z[/"return faults, detected, unused, undetected_nets"/]
  Z --> E(["End"])
```

Measuring over the original logic's faults means "before" and "after" count exactly
the same faults; faults inside the new test logic are not counted.

## Inserting into a mapped design (`insert_test_points`)

```mermaid
flowchart TD
  S(["Start: insert_test_points(design, lib, points, cfg)"]) --> B{"clock<br/>given?"}
  B -->|No| B1["elaborate; trace each flop's clock to an input port;<br/>clock = the port that clocks the most flops"]
  B1 --> B2{"found one?"}
  B2 -->|No| X1["throw: pass --clock"]
  B -->|Yes| C
  B2 -->|Yes| C{"enable name<br/>already used?"}
  C -->|Yes| X2["throw: choose another name"]
  C -->|No| C1["add input port tp_en"]
  C1 --> D["find a plain D flop; find AND2, NAND2, OR2, INV<br/>by truth table"]
  D --> F["k = first point"]
  F --> FL{"point k<br/>left?"}
  FL -->|No| Z[/"return flops and gates added,<br/>clock used, warnings"/]
  Z --> E(["End"])
  FL -->|Yes| G{"net exists?"}
  G -->|No| W["warning: point skipped"] --> FN
  G -->|Yes| H{"kind?"}
  H -->|observe| I["flop: D = net, Q = fresh net"] --> FN
  H -->|control| H0{"library has the<br/>cells needed?"}
  H0 -->|No| X3["throw: library lacks NAND2 and INV"]
  H0 -->|Yes| J["c = fresh net; move every input pin and internal<br/>assign that read the net to c (output ports keep it)"]
  J --> K["ctl flop with D = Q"]
  K --> L{"which<br/>control?"}
  L -->|control-0| M["g = NAND2(tp_en, q); c = AND(net, g)"]
  L -->|"control-1, OR2 found"| N["g = AND(tp_en, q); c = OR2(net, g)"]
  L -->|"control-1, no OR2"| O["g = NAND2(tp_en, q); nb = INV(net);<br/>c = NAND2(nb, g)"]
  M & N & O --> FN["k = next point"]
  FN --> FL
  X1 & X2 & X3 --> EX(["End: error"])
```

`AND` here is an AND2 cell if the library has one, else NAND2 followed by INV. The
new flops are plain D flops; running `rith scan` afterwards turns them into scan
flops and puts them on chains.
