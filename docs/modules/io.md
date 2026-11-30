# Netlist readers and writers

Files: `include/rith/io.hpp`, `src/bench.cpp`, `src/verilog.cpp`, `src/file_io.cpp`

[Back to the index](../README.md) · [Architecture](../architecture.md)

## What it is for

Getting circuits into and out of a `Netlist`:

| Function | File | Direction |
|---|---|---|
| `read_bench` / `write_bench` | `bench.cpp` | ISCAS BENCH format |
| `read_verilog` | `verilog.cpp` | Verilog to `Netlist` (via the [Design view](design.md)) |
| `write_verilog` | `verilog.cpp` | `Netlist` to generic gate-level Verilog |
| `verilog_identifier` | `verilog.cpp` | Escapes names that are not plain Verilog identifiers |
| `read_netlist_file` / `write_netlist_file` | `file_io.cpp` | Picks the format by file extension |

Errors in input files are thrown as `ParseError`, whose message is
`file:line: what went wrong`.

## Picking a format (`file_io.cpp`)

```mermaid
flowchart TD
  S(["Start: read_netlist_file(path, lib)"]) --> A[/"open the file"/]
  A --> O{"opened?"}
  O -->|No| X1["throw: cannot open"]
  O -->|Yes| C{"file extension?"}
  C -->|".v .sv .vg"| V[["read_verilog(in, path, lib)"]]
  C -->|".bench"| R[["read_bench(in, path)"]]
  C -->|other| X2["throw: cannot tell the format"]
  R --> N["name the netlist after the file<br/>(no folder, no extension)"]
  V --> Z[/"return Netlist"/]
  N --> Z
  Z --> E(["End"])
  X1 & X2 --> EX(["End: error"])
```

`write_netlist_file` does the same choice and calls `write_bench` or
`write_verilog`.

## BENCH reader (`read_bench`)

A BENCH file looks like:

```text
INPUT(G1)
OUTPUT(G22)
G10 = NAND(G1, G3)
G5  = DFF(G10)
```

```mermaid
flowchart TD
  S(["Start: read_bench"]) --> B[/"read next line"/]
  B --> B1{"line read?<br/>(not end of file)"}
  B1 -->|Yes| C["drop the '#' comment, trim"]
  C --> D{"line empty?"}
  D -->|Yes| B
  D -->|No| G{"'=' before '('?"}
  G -->|"No: INPUT / OUTPUT line"| H{"keyword?"}
  H -->|INPUT| I["define the net as an Input"] --> B
  H -->|OUTPUT| J["remember the name and line"] --> B
  H -->|other| X1["ParseError: expected INPUT or OUTPUT"]
  G -->|"Yes: gate line"| K["lhs = name before '=';<br/>type = word before '('"]
  K --> L{"known gate<br/>type?"}
  L -->|No| X2["ParseError: unknown gate type"]
  L -->|Yes| M["split the arguments on commas;<br/>get_or_declare each one"]
  M --> N[["define(lhs, type, fan-ins)"]]
  N --> N1{"define()<br/>threw?"}
  N1 -->|Yes| X3["ParseError with the line number"]
  N1 -->|No| B
  B1 -->|"No: end of file"| P["o = first remembered OUTPUT"]
  P --> PL{"output o<br/>left?"}
  PL -->|Yes| Q{"o is driven<br/>by a gate?"}
  Q -->|No| X4["ParseError: output never driven"]
  Q -->|Yes| Q1["add_output(o); o = next"] --> PL
  PL -->|No| F[["finalize()"]]
  F --> Z[/"return Netlist"/]
  Z --> E(["End"])
  X1 & X2 & X3 & X4 --> EX(["End: error"])
```

Outputs are resolved at the end because a BENCH file may list `OUTPUT(x)` before
the line that drives `x`.

`write_bench` writes a short header, then `INPUT(...)` and `OUTPUT(...)` lines, then
one `name = TYPE(fanins)` line per gate in definition order. It refuses outputs
whose port name differs from the driving net, since BENCH cannot express that.

## Verilog reader (`read_verilog`)

`read_verilog` is one line: it parses the file into a `Design` and elaborates it
into a `Netlist`. All the work is in [design.md](design.md).

```mermaid
flowchart TD
  S(["Start: read_verilog(in, file, lib)"]) --> A[["read_verilog_design(in): text to Design"]]
  A --> B[["elaborate(design, lib): Design to gates"]]
  B --> C[/"return the Netlist"/]
  C --> E(["End"])
```

## Generic Verilog writer (`write_verilog`)

This writes a `Netlist` (not a `Design`) as Verilog using only gate primitives and
three small helper modules that rithereal defines itself: `rith_dff`, `rith_dffn`
(falling edge) and `rith_mux2`. It is used by `rith convert`.

```mermaid
flowchart TD
  S(["Start: write_verilog(out, nl)"]) --> B{"an output has the<br/>same name as an input?"}
  B -->|Yes| X1["throw"]
  B -->|No| C["note which helpers are needed:<br/>rising or falling flops, muxes"]
  C --> D{"a flop has<br/>no clock?"}
  D -->|Yes| D0{"name 'rith_clk'<br/>already used?"}
  D0 -->|Yes| X2["throw: rith_clk is reserved"]
  D0 -->|No| D1["add a 'rith_clk' input"] --> F
  D -->|No| F[/"write header, ports, declarations"/]
  F --> G["g = first gate in definition order"]
  G --> GL{"gate g left?"}
  GL -->|Yes| H{"type of g?"}
  H -->|Input| N
  H -->|"Const0 / Const1"| H1[/"assign net = 1'b0 / 1'b1"/]
  H -->|Mux2| H2[/"rith_mux2 instance"/]
  H -->|Dff| H3[/"rith_dff or rith_dffn instance"/]
  H -->|other| H4[/"primitive: and / or / not ... (out, ins)"/]
  H1 & H2 & H3 & H4 --> N["g = next gate"]
  N --> GL
  GL -->|No| I[/"assign renamed outputs; endmodule;<br/>bodies of the helper modules used"/]
  I --> E(["End"])
  X1 & X2 --> EX(["End: error"])
```

## `verilog_identifier`

```mermaid
flowchart TD
  S(["Start: verilog_identifier(name)"]) --> B{"starts with a letter or '_'<br/>and only letters, digits, '_', '$'?"}
  B -->|No| ESC["result = backslash + name + space"]
  B -->|Yes| C{"a Verilog<br/>keyword?"}
  C -->|Yes| ESC
  C -->|No| P["result = name"]
  ESC & P --> R[/"return result"/]
  R --> E(["End"])
```
