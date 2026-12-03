# Structural design view

Files: `include/rith/design.hpp`, `src/design.cpp`

[Back to the index](../README.md) · [Architecture](../architecture.md)

## What it is for

A `Design` keeps a flat Verilog netlist **as written**: library cell instances with
named pin connections, gate primitives, `assign` statements, ports and buses. Passes
that edit the circuit (scan insertion, test point insertion) work on it and write it
back with the original cell names, so the result can go straight back into Design
Compiler, Genus, Tessent or OpenROAD.

`design.cpp` has four parts:

```mermaid
flowchart LR
  T["Verilog text"] --> LEX["Lexer<br/>text to tokens"]
  LEX --> PAR["Parser<br/>tokens to Design"]
  PAR --> D["Design"]
  D --> ELAB["Elaborator<br/>Design + Library to Netlist"]
  D --> WR["write_verilog_design<br/>Design to Verilog text"]
  ELAB --> N["Elaboration:<br/>Netlist + flop_of_instance"]
```

## The data model

| Type | Holds |
|---|---|
| `NetId` | Number of a one-bit net. Special values: `kNoNet` (pin left open), `kConst0Net` (`1'b0`), `kConst1Net` (`1'b1`). A bus bit is its own net, named like `data[3]`. |
| `PortDecl` | Port name, direction, optional bit range. |
| `Instance` | Cell or primitive type, instance name, `positional` (primitives: first connection is the output), list of `PinConn {pin, net}`, source line. |
| `Assign` | `lhs = rhs` or `lhs = ~rhs`; `rhs` may be a constant. |
| `Design` | Name, ports, buses, instances, assigns, the order statements were written in, and the net name table. |

Helpers used by the editing passes: `net()` (find or create), `find_net()`,
`fresh_net(prefix)` and `fresh_instance_name(prefix)` (a name not used yet),
`add_port()`, `add_instance()`, `add_assign()`, `Instance::connect()`.

## Lexer

```mermaid
flowchart TD
  S(["Start: Lexer::run"]) --> A["skip spaces, newlines (counted), // and /* */ comments,<br/>(* attributes *), ` compiler directives"]
  A --> A1{"block comment or<br/>attribute unclosed?"}
  A1 -->|Yes| X["ParseError: unterminated comment"] --> EX(["End: error"])
  A1 -->|No| B{"end of text?"}
  B -->|Yes| Z[/"return tokens + End token"/]
  Z --> E(["End"])
  B -->|No| C{"next character?"}
  C -->|backslash| C1["escaped identifier: up to the next space"]
  C -->|"letter, _ or $"| C2["identifier"]
  C -->|"digit or apostrophe"| C3["number, including sized forms like 1'b0, 4'hF"]
  C -->|other| C4["one-character symbol"]
  C1 & C2 & C3 & C4 --> D["add the token"]
  D --> A
```

## Parser

The parser makes one pass over the tokens. It has no knowledge of cells; the
elaborator checks those later.

```mermaid
flowchart TD
  S(["Start: Parser::run"]) --> B{"more tokens?"}
  B -->|Yes| C["expect 'module', read its name"]
  C --> D{"rith_dff, rith_dffn<br/>or rith_mux2?"}
  D -->|Yes| D1["skip to endmodule<br/>(rithereal's own helper modules)"] --> B
  D -->|No| F{"already have a<br/>top module?"}
  F -->|Yes| X1["ParseError: hierarchy not supported, flatten first"]
  F -->|No| G[["module_body()"]] --> B
  B -->|No| H{"found a<br/>module?"}
  H -->|No| X2["ParseError: no module found"]
  H -->|Yes| I["order ports as in the header;<br/>non-ANSI ports take their direction from the body"]
  I --> J{"a header port has<br/>no direction?"}
  J -->|Yes| X3["ParseError: port has no direction"]
  J -->|No| Z[/"return Design"/]
  Z --> E(["End"])
  X1 & X2 & X3 --> EX(["End: error"])
```

```mermaid
flowchart TD
  S(["Start: module_body"]) --> P{"'#' parameters?"}
  P -->|Yes| X0["ParseError: parameterised modules not supported"]
  P -->|No| H["read the port list in ( ):<br/>ANSI 'input [3:0] a' declares now,<br/>non-ANSI 'a' records the name"]
  H --> L["read the next module item keyword"]
  L --> K{"keyword?"}
  K -->|endmodule| E(["End"])
  K -->|"input, output, wire,<br/>reg, logic, tri"| DEC["declaration: optional range, names;<br/>buses remembered, port bits become nets"] --> L
  K -->|"supply0, supply1, inout"| X1["ParseError: not supported"]
  K -->|assign| AS["assign: lhs = net, ~net or constant;<br/>comma lists allowed"] --> L
  K -->|"and, nand, or, nor,<br/>xor, xnor, not, buf"| PR["primitive: optional name,<br/>positional (out, in, in, ...)"] --> L
  K -->|"always, initial, function,<br/>task, parameter, generate"| X2["ParseError: behavioural code not supported"]
  K -->|any other word| CE["cell instance: type name ( .PIN(net), ... );<br/>named connections only, empty () = open pin"] --> L
  X0 & X1 & X2 --> EX(["End: error"])
```

A net reference (`net_ref`) is a constant (`1'b0`, `0`, `1'h1`), a bus bit
(`data[3]`), a one-bit bus used by its name, or a plain net. Concatenations
(`{a, b}`), part-selects (`a[3:0]`), multi-bit constants and `x`/`z` values give a
clear error.

## Elaborator: Design to gates

`elaborate()` builds a `Netlist` of primitive gates from the `Design`. It also fills
`flop_of_instance`, which says for each instance which `Dff` gate it became, so the
scan and TPI passes can map results back to instances.

```mermaid
flowchart TD
  S(["Start: Elaborator::run"]) --> B["every input port bit: an Input gate,<br/>recorded as a port pin"]
  B --> C["st = first statement, in the order written"]
  C --> CL{"statement<br/>left?"}
  CL -->|Yes| D{"assign or<br/>instance?"}
  D -->|assign| AS["constant: Const0 / Const1;<br/>net: Buf; ~net: Not"]
  D -->|instance| IN[["instance()"]]
  AS & IN --> N["st = next statement"] --> CL
  CL -->|No| O["o = first output port bit"]
  O --> OL{"output bit<br/>left?"}
  OL -->|Yes| OD{"driven?"}
  OD -->|No| X1["ParseError: output never driven"]
  OD -->|Yes| OA["add_output; record as a port pin;<br/>o = next"] --> OL
  OL -->|No| W["add a warning if latches were<br/>modeled as transparent"]
  W --> F[["Netlist::finalize()"]]
  F --> FL{"finalize<br/>threw?"}
  FL -->|Yes| X2["ParseError: loop or undriven net"]
  FL -->|No| P["classify port pins that only clock flops<br/>or reach no modelled pin"]
  P --> Z[/"return Elaboration: netlist,<br/>flop_of_instance, cell pins"/]
  Z --> E(["End"])
  X1 & X2 --> EX(["End: error"])
```

Constant nets become two shared gates, `rith_const0` and `rith_const1`, created on
first use.

### `instance()`: what kind of cell is it?

```mermaid
flowchart TD
  S(["Start: instance(inst)"]) --> P{"positional<br/>(gate primitive)?"}
  P -->|Yes| P1["one gate of that type:<br/>output = conns[0], inputs = the rest"] --> E(["End"])
  P -->|No| Y{"cell type?"}
  Y -->|"$_BUF_, $_NOT_, $_AND_ ... $_XNOR_"| Y1["one gate (Yosys generic cell: A, B, Y)"] --> E
  Y -->|"$_ANDNOT_, $_ORNOT_"| Y2["Not on B, then And / Or"] --> E
  Y -->|"$_MUX_, rith_mux2"| Y3["Mux2 (S, A, B)"] --> E
  Y -->|"$_DFF_P_, $_DFF_N_,<br/>rith_dff, rith_dffn"| Y4["Dff on Q from D, clock C, edge from the name;<br/>record flop_of_instance"] --> E
  Y -->|"other $_DFF*, $_SDFF*,<br/>$_DLATCH*"| X1["ParseError: Yosys cell not supported yet"]
  Y -->|in the Liberty library| L[["library_cell()"]] --> E
  Y -->|"unknown, no connections<br/>(fill, tap from P&R)"| Y5["skip it; one warning with the count"] --> E
  Y -->|unknown, connected| X2["ParseError: unknown cell, pass its Liberty library"]
  X1 & X2 --> EX(["End: error"])
```

### `library_cell()`: expand a Liberty cell into gates

```mermaid
flowchart TD
  S(["Start: library_cell(cell, inst)"]) --> B{"statetable, or latch<br/>without data_in?"}
  B -->|Yes| X1["ParseError: not supported yet (clock gates)"]
  B -->|No| C{"every connected pin<br/>exists on the cell?"}
  C -->|No| X2["ParseError: cell has no pin ..."]
  C -->|Yes| R["count how often the functions read each input pin<br/>(a pin read twice gets its own Buf when built)"]
  R --> D{"cell has an<br/>ff group?"}
  D -->|Yes| F0{"next_state and<br/>clocked_on present?"}
  F0 -->|No| X3["ParseError: flop lacks next_state or clocked_on"]
  F0 -->|Yes| F1["name the flop after the net on its Q pin<br/>(output whose function is IQ), else 'inst/IQ'"]
  F1 --> F2[["dn = build(next_state)"]]
  F2 --> F2a{"clear or preset<br/>in the ff group?"}
  F2a -->|Yes| F2b[["build(clear) as 'inst/$clear',<br/>build(preset) as 'inst/$preset'"]]
  F2b --> F2c["dn = clear ? 0 : preset ? 1 : dn;<br/>set_async"] --> F3
  F2a -->|No| F3["define the flop as Dff(dn)"]
  F3 --> G{"clocked_on is one pin,<br/>or NOT of one pin?"}
  G -->|No| X4["ParseError: only a single clock pin supported"]
  G -->|Yes| H["set_clock(that pin's net, falling edge if negated);<br/>record flop_of_instance"]
  H --> O
  D -->|No| O["p = first output pin"]
  O --> OL{"output pin<br/>left?"}
  OL -->|Yes| O1{"connected and<br/>not the Q pin?"}
  O1 -->|No| ON["p = next output pin"]
  O1 -->|Yes| O2{"has a<br/>function?"}
  O2 -->|No| X5["ParseError: output pin has no function"]
  O2 -->|Yes| O3[["build(function, the pin's net)"]] --> ON
  ON --> OL
  OL -->|No| PN["record every cell pin and its fault site<br/>(clock pins kept apart)"]
  PN --> E(["End"])
  X1 & X2 & X3 & X4 & X5 --> EX(["End: error"])
```

**Asynchronous clear and preset.** A Liberty `ff` group's `clear` and `preset` become
gates named `<instance>/$clear` and `<instance>/$preset` that are 1 while the control
is active, and the flop's D input becomes `clear ? 0 : preset ? 1 : D` (clear wins).
That is what the flop holds after a clock edge with the control on, so the
cycle-based view stays right as long as the control does not change the state between
edges. ATPG holds the reset inputs off ([`async_inputs`](netlist.md) finds them), and
the STIL simulators apply the controls as they act on a tester, between edges too.
The RN pin is then an ordinary modelled pin with two faults.


`build(expr, out)` turns a `LibExpr` tree into gates, recursively:

```mermaid
flowchart TD
  S(["Start: build(expr, out)"]) --> T{"kind of<br/>expr?"}
  T -->|"0 or 1"| C["place a Const0 / Const1 gate"]
  T -->|"And / Or / Xor"| G1[["build(each argument)"]] --> G2["place one And / Or / Xor<br/>with those fan-ins"]
  T -->|"Not of And / Or / Xor"| N1[["build(each inner argument)"]] --> N2["place one Nand / Nor / Xnor"]
  T -->|"Not of anything else"| M1[["build(the argument)"]] --> M2["place a Not"]
  T -->|Var| V{"which variable?"}
  V -->|flop IQ| VQ["src = the flop gate"]
  V -->|flop IQN| VQN["src = one shared Not of the flop"]
  V -->|"latch IQ / IQN"| VL[["src = build(data_in), the latch is transparent<br/>(IQN: one shared Not of it)"]]
  V -->|input pin| VP{"pin<br/>connected?"}
  VP -->|No| X["ParseError: no connection on input"] --> EX(["End: error"])
  VP -->|Yes| VP1{"pin read more than once<br/>and not a constant?"}
  VP1 -->|Yes| VB["src = one shared Buf 'inst/PIN' of its net"]
  VP1 -->|No| VN["src = the pin's net"]
  VQ & VQN & VL & VB & VN --> O{"out<br/>given?"}
  O -->|Yes| OB["place a Buf from src onto out"]
  O -->|No| OR[/"return src"/]
  C & G2 & N2 & M2 & OB --> PL["'place' uses out if given,<br/>else a fresh net 'inst/$k'"]
  PL --> R[/"return the placed gate"/]
  OR & R --> E(["End"])
```

## Writer (`write_verilog_design`)

```mermaid
flowchart TD
  S(["Start: write_verilog_design(out, d)"]) --> B[/"module header with the port names;<br/>input / output declarations with ranges"/]
  B --> C["n = first net"]
  C --> CL{"net left?"}
  CL -->|Yes| C1{"a port?"}
  C1 -->|Yes| CN["n = next net"]
  C1 -->|No| C2{"bit of a bus<br/>already declared?"}
  C2 -->|Yes| CN
  C2 -->|No| C3[/"wire declaration<br/>('wire [m:l] bus' for a bus)"/] --> CN
  CN --> CL
  CL -->|No| D["st = first statement, in the original order"]
  D --> DL{"statement<br/>left?"}
  DL -->|Yes| F{"kind?"}
  F -->|assign| G[/"assign lhs = [~]rhs"/]
  F -->|primitive| H[/"type name ( out, in, ... )"/]
  F -->|cell| I[/"type name ( .PIN(net), ... );<br/>open pins as .PIN()"/]
  G & H & I --> DN["st = next statement"] --> DL
  DL -->|No| J[/"endmodule; then the rith_dff / rith_dffn /<br/>rith_mux2 bodies if used"/]
  J --> E(["End"])
```

Bus bits keep their bus syntax (`data[3]`), other names are escaped only when they
need it, and constants print as `1'b0` / `1'b1`. The design round-trips: reading
and writing again gives the same netlist.
