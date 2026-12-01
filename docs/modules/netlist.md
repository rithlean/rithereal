# Netlist core

Files: `include/rith/netlist.hpp`, `src/netlist.cpp`, `include/rith/eval.hpp`

[Back to the index](../README.md) · [Architecture](../architecture.md)

## What it is for

`Netlist` is the data structure every analysis in rithereal works on. It is a flat
graph of primitive gates. Each gate drives exactly one net, and the net carries the
gate's name, so "gate" and "net" mean the same thing here and share one number, the
`GateId`.

Gate types (`GateType`): `Input`, `Const0`, `Const1`, `Buf`, `Not`, `And`, `Nand`,
`Or`, `Nor`, `Xor`, `Xnor`, `Mux2` (fan-ins are select, in0, in1) and `Dff` (one
fan-in, D; the clock is stored separately in `Gate::clock`). `Undefined` marks a net
that has been mentioned but not yet driven.

**Sources** (`is_source`) are inputs, constants and flops. In the full-scan view
they are where values start, so levelization begins from them.

## Life of a Netlist

A `Netlist` is built in two phases: first you add gates, then `finalize()` freezes
it and computes everything the analyses need.

```mermaid
flowchart TD
  S(["Start: a reader builds a Netlist"]) --> A[/"read the next statement<br/>from the file"/]
  A --> B{"statement<br/>found?"}
  B -->|Yes| C["get_or_declare() each net it names<br/>(placeholder if new)"]
  C --> D[["define() the gate it drives"]]
  D --> A
  B -->|No| F[["finalize()"]]
  F --> G{"finalize()<br/>succeeded?"}
  G -->|Yes| H["Netlist is frozen:<br/>queries are allowed"]
  H --> E(["End"])
  G -->|No| X["undriven net or loop:<br/>discard the Netlist"]
  X --> EX(["End: error"])
```

Readers can mention a net before the gate that drives it appears in the file
(BENCH and Verilog both allow this). `get_or_declare()` handles that by creating an
`Undefined` placeholder that `define()` fills in later.

## `define()`: giving a gate its type

```mermaid
flowchart TD
  S(["Start: define(id, type, fanins)"]) --> B{"netlist already<br/>finalized?"}
  B -->|Yes| E1["throw: netlist is finalized"]
  B -->|No| C{"gate already<br/>has a type?"}
  C -->|Yes| E2["throw: more than one driver"]
  C -->|No| D{"fan-in count allowed<br/>for this type?"}
  D -->|No| E3["throw: wrong number of inputs"]
  D -->|Yes| F{"every fan-in<br/>id exists?"}
  F -->|No| E4["throw: invalid fanin id"]
  F -->|Yes| G["store type and fan-ins;<br/>append to definition order"]
  G --> H{"type is<br/>Input?"}
  H -->|Yes| I["add to inputs list"]
  H -->|No| J{"type is<br/>Dff?"}
  J -->|Yes| L["add to flops list"]
  J -->|No| E(["End"])
  I --> E
  L --> E
  E1 & E2 & E3 & E4 --> EX(["End: error"])
```

Allowed fan-in counts (`arity()`): inputs and constants 0; `Buf`, `Not`, `Dff` 1;
`Mux2` 3; AND/OR/XOR families 1 or more.

## `finalize()`: freezing the graph

```mermaid
flowchart TD
  S(["Start: finalize()"]) --> B{"already<br/>finalized?"}
  B -->|Yes| E(["End"])
  B -->|No| C["look for gates still Undefined"]
  C --> D{"any undriven<br/>nets?"}
  D -->|Yes| X1["throw: N undriven nets"]
  D -->|No| F["pack fan-ins into one array<br/>with an offset per gate (CSR)"]
  F --> G["count each gate's consumers,<br/>fill the fan-out array (CSR)"]
  G --> H["mark finalized"]
  H --> I["queue every source;<br/>for other gates, pending = fan-in count"]
  I --> J{"queue has a<br/>gate u left?"}
  J -->|Yes| K["take u; set v = first consumer of u"]
  K --> K1{"consumer v<br/>left?"}
  K1 -->|Yes| K2{"v is a<br/>source?"}
  K2 -->|Yes| K5["v = next consumer"]
  K2 -->|No| K3["level(v) = max(level(v), level(u) + 1);<br/>pending(v) = pending(v) - 1"]
  K3 --> K4{"pending(v)<br/>= 0?"}
  K4 -->|Yes| K6["add v to the queue"] --> K5
  K4 -->|No| K5
  K5 --> K1
  K1 -->|No| J
  J -->|No| L{"every gate<br/>was queued?"}
  L -->|No| X2["throw: combinational loop<br/>through the gates still pending"]
  L -->|Yes| M["depth = highest level"]
  M --> E
  X1 & X2 --> EX(["End: error"])
```

Step 4 is Kahn's topological sort. Flops count as sources, so the wire from a
gate into a flop's D pin is "cut": loops through flops are fine, loops made only of
gates are an error.

**CSR** (compressed sparse row) means all fan-in lists sit back to back in one big
array, and `fanin_off_[g]` .. `fanin_off_[g+1]` marks gate `g`'s slice. It uses less
memory and is faster to walk than one small vector per gate.

```mermaid
flowchart LR
  subgraph offsets["fanin_off_"]
    o0["g0: 0"] --- o1["g1: 0"] --- o2["g2: 2"] --- o3["g3: 4"]
  end
  subgraph data["fanin_data_"]
    d0["0"] --- d1["1"] --- d2["0"] --- d3["2"]
  end
  o1 -. "g1 fan-ins = data[0..2)" .-> d0
  o2 -. "g2 fan-ins = data[2..4)" .-> d2
```

## Other functions in `netlist.cpp`

| Function | What it does |
|---|---|
| `to_string(GateType)` | Name of a type, e.g. `NAND`. |
| `gate_type_from_string()` | Reverse lookup, case-insensitive; accepts `BUFF`, `INV`, `MUX2`. |
| `find(net)` | Gate id by name, or `kNoGate`. |
| `add_gate()` | `get_or_declare` + `define` for a brand new name. |
| `set_clock()` | Records a flop's clock net and edge. |
| `set_async()` | Records a flop's asynchronous clear and preset gates (1 = active). |
| `async_inputs()` | The input ports that drive clears and presets through buffers and inverters, with the value that keeps them off (`rst_n` -> 1); flops whose control comes from logic are returned as untraced. |
| `add_output()` | Adds a primary output port pointing at a driver gate; rejects duplicates. |
| `fanins()` / `fanouts()` | Slices of the CSR arrays (fan-ins also work before finalize). |
| `count(type)` | How many gates of a type. |

## `eval.hpp`: one gate, 64 patterns

`eval_gate(type, n, in)` computes a gate's output for 64 patterns at once. A `Word`
is a 64-bit integer and each bit is one pattern, so an AND of 64 patterns is one `&`
instruction. `in(i)` is a small function that returns the word on input pin `i`;
the logic simulator passes real values, the fault simulator passes faulty ones.

```mermaid
flowchart TD
  S(["Start: eval_gate(type, n, in)"]) --> T{"gate type?"}
  T -->|Const0| R0["r = all zeros"]
  T -->|Const1| R1["r = all ones"]
  T -->|Buf| RB["r = in(0)"]
  T -->|Not| RN["r = NOT in(0)"]
  T -->|Mux2| RM["s = in(0); r takes in(1) where s is 0<br/>and in(2) where s is 1"]
  T -->|"And, Nand, Or, Nor,<br/>Xor, Xnor"| A0["r = first input; i = 1"]
  A0 --> A1{"i < n?"}
  A1 -->|Yes| A2["r = r AND / OR / XOR in(i);<br/>i = i + 1"]
  A2 --> A1
  A1 -->|No| A3{"inverting type<br/>(Nand, Nor, Xnor)?"}
  A3 -->|Yes| A4["r = NOT r"]
  A3 -->|No| RET
  A4 --> RET
  T -->|"Input, Dff, other"| RZ["r = 0 (the caller sets sources)"]
  R0 & R1 & RB & RN & RM & RZ --> RET[/"return r"/]
  RET --> E(["End"])
```
