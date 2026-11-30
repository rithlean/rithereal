# Logic simulation

Files: `include/rith/sim.hpp`, `src/sim.cpp`

[Back to the index](../README.md) · [Architecture](../architecture.md)

## What it is for

Two jobs:

1. `simulate()` works out the value on every net for a block of 64 patterns at
   once (one bit per pattern), in the full-scan view.
2. `compare_by_simulation()` checks whether two netlists behave the same, by
   feeding both the same random patterns and comparing outputs and flop next states.
   `rith equiv` uses it.

## `simulate()`

```mermaid
flowchart TD
  S(["Start: simulate(nl, pi_words, state_words)"]) --> B{"netlist finalized and<br/>word counts match?"}
  B -->|No| X["throw NetlistError"] --> EX(["End: error"])
  B -->|Yes| C["v = one Word per gate, all 0"]
  C --> D["put pi_words on the inputs,<br/>state_words on the flop outputs"]
  D --> F["g = first gate in topo_order"]
  F --> L{"gate g<br/>left?"}
  L -->|Yes| G{"g is Input<br/>or Dff?"}
  G -->|Yes| N["g = next gate"]
  G -->|No| H["v[g] = eval_gate(type, fan-in words)"]
  H --> N
  N --> L
  L -->|No| R[/"return v"/]
  R --> E(["End"])
```

Because gates are visited in level order, every fan-in value is ready before the
gate that reads it. The value of a flop's D input (`v[fanins(flop)[0]]`) is the
flop's **next state**.

## `compare_by_simulation()`

```mermaid
flowchart TD
  S(["Start: compare_by_simulation(a, b, options)"]) --> B["match inputs, flops and outputs by name"]
  B --> C{"names line up?<br/>(tied or ignored ports may<br/>exist in only one)"}
  C -->|No| X["throw: what exists in only one netlist"] --> EX(["End: error"])
  C -->|Yes| G["observation list: every output not ignored,<br/>plus every flop's next state"]
  G --> H["blk = 1"]
  H --> HL{"blk <= blocks?"}
  HL -->|Yes| I["random words on a's inputs and flops,<br/>copied to b's matching ones;<br/>tied inputs fixed, others random"]
  I --> J["va = simulate(a); vb = simulate(b)"]
  J --> K{"any observation<br/>point differs?"}
  K -->|Yes| L[/"report: not equivalent,<br/>first mismatch"/]
  L --> E(["End"])
  K -->|No| M["blk = blk + 1"]
  M --> HL
  HL -->|No| N[/"report: equivalent after<br/>blocks x 64 patterns"/]
  N --> E
```

`EquivalenceOptions` adds two things for comparing scanned netlists. `tie` holds an
input at 0 or 1 in whichever netlist has it (for example `SE` off for mission mode);
`ignore` names ports that may exist in only one netlist: such an input gets random
values, and an output named there is not compared. A tied or ignored input may exist
in only one netlist even if it has fan-out.

This finds most real differences quickly, but it is a random check, not a formal
proof. Flops are matched by name, so both netlists must use the same flop names.
