# Testability: SCOAP and COP

Files: `include/rith/testability.hpp`, `src/testability.cpp`

[Back to the index](../README.md) · [Architecture](../architecture.md)

## What it is for

Before simulating any faults, you can estimate how hard each net is to test just by
looking at the circuit's structure. Both measures here do that in two sweeps:

- a **forward** sweep (inputs to outputs) for *controllability*: how hard is it to
  make this net 0 or 1?
- a **backward** sweep (outputs to inputs) for *observability*: how hard is it to see
  this net at an output?

Both use the full-scan view: flops count as inputs (their Q) and as outputs (their D).

| Measure | Per net | Meaning | Good value |
|---|---|---|---|
| SCOAP `cc0`, `cc1` | integer | effort to set the net to 0 / 1 | small |
| SCOAP `co` | integer | effort to see the net | small (0 at an output) |
| COP `p1` | probability | chance the net is 1 under random inputs | near 0.5 |
| COP `obs` | probability | chance a change on the net reaches an output | near 1 |

COP also gives the chance a random pattern detects a stem fault:
`detect_sa0 = p1 × obs` and `detect_sa1 = (1 − p1) × obs`. `rith testability` sorts
nets by the smaller of the two to list the hardest ones. These numbers are also the
features and the baseline for [test point insertion](tpi.md).

## Overall flow

```mermaid
flowchart TD
  S(["Start: compute_scoap(nl) or compute_cop(nl)"]) --> A{"netlist<br/>finalized?"}
  A -->|No| X["throw NetlistError"] --> EX(["End: error"])
  A -->|Yes| B[["forward sweep in topo_order:<br/>controllability"]]
  B --> C[["backward sweep in reverse topo_order:<br/>observability"]]
  C --> R[/"return one entry per net"/]
  R --> E(["End"])
```

## SCOAP (`compute_scoap`)

Numbers are capped at `kScoapInf` (2^30), which means "impossible".

### Forward: controllability

```mermaid
flowchart TD
  S(["Start: SCOAP forward sweep"]) --> I["cc0 = cc1 = impossible for every net;<br/>g = first gate in topo_order"]
  I --> L{"gate g<br/>left?"}
  L -->|No| E(["End"])
  L -->|Yes| T{"type of g?"}
  T -->|"Input or Dff"| S1["cc0 = cc1 = 1"]
  T -->|Const0| K0["cc0 = 0"]
  T -->|Const1| K1["cc1 = 0"]
  T -->|"Buf / Not"| BN["copy from the input<br/>(swapped for Not), + 1"]
  T -->|"And / Nand /<br/>Or / Nor"| AO["controlling value: cheapest single input + 1;<br/>non-controlling value: sum of all inputs + 1;<br/>swap for Nand / Nor"]
  T -->|"Xor / Xnor"| XO["cheapest even and odd parity, input by input;<br/>cc0 = even + 1, cc1 = odd + 1 (swap for Xnor)"]
  T -->|Mux2| MX["cc0 = min(sel at 0 + in0 at 0, sel at 1 + in1 at 0) + 1;<br/>cc1 the same with 1"]
  S1 & K0 & K1 & BN & AO & XO & MX --> N["g = next gate"]
  N --> L
```

Example for AND: to get a 0 you only need one input at 0 (take the cheapest); to get
a 1 you need all inputs at 1 (add them up).

### Backward: observability

```mermaid
flowchart TD
  S(["Start: SCOAP backward sweep"]) --> I["co = 0 at every primary output and flop D input,<br/>impossible elsewhere; g = last gate in topo_order"]
  I --> L{"gate g<br/>left?"}
  L -->|No| E(["End"])
  L -->|Yes| C{"g is a source, or<br/>co[g] impossible?"}
  C -->|Yes| N["g = previous gate"]
  C -->|No| P["p = first input pin of g"]
  P --> PL{"pin p<br/>left?"}
  PL -->|No| N
  PL -->|Yes| SD{"type of g?<br/>(side = cost of the other inputs)"}
  SD -->|"Buf / Not"| E0["side = 0"]
  SD -->|"And / Nand"| E1["side = sum of cc1 of the others"]
  SD -->|"Or / Nor"| E2["side = sum of cc0 of the others"]
  SD -->|"Xor / Xnor"| E3["side = sum of min(cc0, cc1) of the others"]
  SD -->|"Mux2, p = select"| E4["side = cheapest way to make the data inputs differ"]
  SD -->|"Mux2, p = data"| E5["side = cc0 / cc1 of the select"]
  E0 & E1 & E2 & E3 & E4 & E5 --> O["co[input net] = min(co[input net], co[g] + side + 1);<br/>p = next pin"]
  O --> PL
  N --> L
```

## COP (`compute_cop`)

### Forward: probability of 1

```mermaid
flowchart TD
  S(["Start: COP forward sweep"]) --> I["g = first gate in topo_order"]
  I --> L{"gate g<br/>left?"}
  L -->|No| E(["End"])
  L -->|Yes| T{"type of g?"}
  T -->|"Input or Dff"| S1["p1 = 0.5"]
  T -->|"Const0 / Const1"| K["p1 = 0 / 1"]
  T -->|"Buf / Not"| BN["p1 = p, or 1 - p"]
  T -->|"And / Nand"| AN["p1 = product of input p1<br/>(1 - that for Nand)"]
  T -->|"Or / Nor"| OR["p1 = 1 - product of (1 - p1)<br/>(without the 1 - for Nor)"]
  T -->|"Xor / Xnor"| XR["fold q = q(1 - r) + (1 - q)r<br/>(1 - that for Xnor)"]
  T -->|Mux2| MX["p1 = (1 - s) p(in0) + s p(in1)"]
  S1 & K & BN & AN & OR & XR & MX --> N["g = next gate"]
  N --> L
```

Inputs are treated as independent. That is exact for trees but only an estimate
where a signal splits and later rejoins (reconvergent fan-out). This is why TPI
re-checks its choices with real fault simulation.

### Backward: observability

```mermaid
flowchart TD
  S(["Start: COP backward sweep"]) --> I["not_obs = 0 at outputs and flop D inputs, 1 elsewhere;<br/>g = last gate in topo_order"]
  I --> L{"gate g<br/>left?"}
  L -->|No| E(["End"])
  L -->|Yes| A["obs[g] = 1 - not_obs[g]"]
  A --> C{"g is a source,<br/>or obs[g] = 0?"}
  C -->|Yes| N["g = previous gate"]
  C -->|No| P["p = first input pin of g"]
  P --> PL{"pin p<br/>left?"}
  PL -->|No| N
  PL -->|Yes| SD["side = chance the other inputs let a change through<br/>(And: product of their p1; Or: product of 1 - p1;<br/>Xor, Buf, Not: 1; Mux2: select or data rule)"]
  SD --> M["not_obs[input net] = not_obs[input net] x (1 - obs[g] x side);<br/>p = next pin"]
  M --> PL
  N --> L
```

A net that feeds several gates is seen if *any* branch sees it. Treating the
branches as independent gives `obs(stem) = 1 − Π(1 − obs(branch))`, which is the
running product `not_obs`.
