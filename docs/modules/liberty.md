# Liberty library reader

Files: `include/rith/liberty.hpp`, `src/liberty.cpp`, `src/libfunc.hpp`

[Back to the index](../README.md) · [Architecture](../architecture.md)

## What it is for

A Liberty file (`.lib`) is the chip factory's description of its cells. rithereal
reads only the **logic** part of it and skips timing and power:

- each pin's name, direction, Boolean `function` and `signal_type` (scan pins);
- the `ff` group of flip-flops (`next_state`, `clocked_on`, `clear`, `preset`);
- a cell's `latch` group (state names, `data_in`, `enable`), and whether it has a
  `statetable` group (not supported yet);
- whether a cell is a scan cell (`test_cell` group or `test_scan_*` signal types).

This lets the [Design elaborator](design.md) turn any library cell into primitive
gates, and lets [scan insertion](scan.md) and [TPI](tpi.md) find the cells they need
by what they do rather than by name.

## Reading a library

Reading happens in three steps: split the text into tokens, build a tree of groups,
then pick the cells out of the tree.

```mermaid
flowchart LR
  T[".lib text"] --> L["lex()<br/>tokens: words, strings,<br/>symbols { } ( ) : ; ,"]
  L --> P["GroupParser<br/>tree of Group:<br/>type, args, attributes, child groups"]
  P --> M["read_liberty:<br/>check top group is 'library';<br/>make_cell() for each 'cell' group"]
  M --> LIB["Library<br/>name + map of LibCell"]
```

### `lex()`

```mermaid
flowchart TD
  S(["Start: lex(text)"]) --> A["i = 0, line = 1, tokens = empty"]
  A --> L{"i < length?"}
  L -->|No| Z[/"return tokens + End token"/]
  Z --> E(["End"])
  L -->|Yes| B{"character at i?"}
  B -->|newline| B1["line = line + 1; i = i + 1"] --> L
  B -->|"space, or backslash<br/>before newline"| B2["skip it"] --> L
  B -->|"/* or //"| B3["skip the comment<br/>(count its newlines)"] --> B3a{"comment<br/>closed?"}
  B3a -->|Yes| L
  B3a -->|No| X1["ParseError: unterminated comment"]
  B -->|double quote| S1["read up to the closing quote"] --> S2{"closed?"}
  S2 -->|Yes| S3["add a String token"] --> L
  S2 -->|No| X2["ParseError: unterminated string"]
  B -->|"{ } ( ) : ; ,"| Y["add a one-character Sym token"] --> L
  B -->|word character| W["read the run of word characters<br/>(letters, digits, _ . - + [ ] ! ' * & | ^ / $ < > = @);<br/>add a Word token"] --> L
  B -->|other| X3["ParseError: unexpected character"]
  X1 & X2 & X3 --> EX(["End: error"])
```

Function operators such as `!`, `&`, `|` are word characters, so an unquoted
function stays in one piece.

### `GroupParser`

Liberty has three kinds of statement, and the parser tells them apart by what
follows the name:

```mermaid
flowchart TD
  S(["Start: body(group)"]) --> B{"next token?"}
  B -->|"}"| C["consume it"] --> E(["End: group complete"])
  B -->|end of file| X1["ParseError: missing '}'"]
  B -->|not a Word| X2["ParseError: unexpected token"]
  B -->|Word| N["name = the word"]
  N --> F{"token after<br/>the name?"}
  F -->|":"| G["simple attribute: join words up to<br/>';' or '}'; store name = value"] --> B
  F -->|"("| H["read the argument list"]
  H --> I{"followed<br/>by '{'?"}
  I -->|Yes| J[["body(child group)<br/>(recursion)"]] --> K["add the child group"] --> B
  I -->|No| L["complex attribute name(args);<br/>store the first argument"] --> B
  F -->|other| X3["ParseError: expected ':' or '('"]
  X1 & X2 & X3 --> EX(["End: error"])
```

### `make_cell()`

```mermaid
flowchart TD
  S(["Start: make_cell(cell group)"]) --> A["cell name = first argument;<br/>sub = first child group"]
  A --> L{"child group<br/>left?"}
  L -->|Yes| C{"type of<br/>the child?"}
  C -->|pin| P["one LibPin per name in pin(...):<br/>direction, function, signal_type;<br/>a test_scan* signal_type sets is_scan"]
  C -->|ff| F["LibFlop: iq, iqn, next_state,<br/>clocked_on, clear, preset"]
  C -->|latch| LA["LibLatch: state names,<br/>data_in, enable"]
  C -->|statetable| ST["has_statetable = true"]
  C -->|test_cell| T["is_scan = true; copy signal_type<br/>from its pins to the cell's pins"]
  C -->|"other (timing, power ...)"| NX
  P & F & LA & ST & T --> NX["sub = next child group"]
  NX --> L
  L -->|No| Z[/"return LibCell"/]
  Z --> E(["End"])
```

`merge_into()` joins several libraries (from repeated `--lib` options); a later
file wins when two define the same cell name.

## Boolean functions (`parse_liberty_function`)

Cell functions such as `"!(A1 & A2) | B"` or `"(D&!SE) | (SI&SE)"` are parsed into
a small tree, `LibExpr`, by a recursive-descent parser. Operator strength, from
strongest to weakest:

| Strength | Operators | Meaning |
|---|---|---|
| 1 | `!x`, `x'` | NOT |
| 2 | `^` | XOR |
| 3 | `&`, `*`, or just a space (`A B`) | AND |
| 4 | `\|`, `+` | OR |

There is one function per strength level; each calls the next stronger one for its
operands. `parse_or` is shown here; `parse_and` (operators `&`, `*` or nothing between
two operands) and `parse_xor` (operator `^`) run the same loop.

```mermaid
flowchart TD
  S(["Start: parse_or()"]) --> A[["e = parse_and()"]]
  A --> B{"next character<br/>is '|' or '+'?"}
  B -->|Yes| C["consume it"]
  C --> D[["r = parse_and()"]]
  D --> F["e = Or(e, r)<br/>(flattened: one Or node, many arguments)"]
  F --> B
  B -->|No| R[/"return e"/]
  R --> E(["End"])
```

The two strongest levels handle NOT, brackets and names:

```mermaid
flowchart TD
  S(["Start: parse_unary()"]) --> A{"next character<br/>is '!'?"}
  A -->|Yes| B["consume it"] --> C[["a = parse_unary()<br/>(recursion)"]] --> D["e = Not(a)"] --> R
  A -->|No| P{"next character<br/>(parse_primary)?"}
  P -->|"("| P1["consume it"] --> P2[["e = parse_or()"]] --> P3{"next is ')'?"}
  P3 -->|No| X["error: missing ')'"] --> EX(["End: error"])
  P3 -->|Yes| P4["consume it"] --> Q
  P -->|name or digit| V["e = Var(name);<br/>'0' and '1' become Const0 / Const1"] --> Q
  P -->|other| X2["error: unexpected character"] --> EX
  Q{"next character<br/>is an apostrophe?"}
  Q -->|Yes| Q1["consume it; e = Not(e)"] --> Q
  Q -->|No| R[/"return e"/]
  R --> E(["End"])
```

`binary()` flattens chains, so `A & B & C` becomes one AND node with three
arguments instead of a nest of two-input nodes.

## `libfunc.hpp`: evaluating functions by truth table

This private header is shared by `scan.cpp` and `tpi.cpp`. It answers questions
like "do these two cells do the same thing?" by trying every combination of inputs.

| Function | What it does |
|---|---|
| `eval(expr, ff, env)` | Value of a function for one set of input values. The flop's state variable (for example `IQ`) is read from a shared name `@IQ`, so two different cells' states can be compared. `IQN` reads as NOT `@IQ`. |
| `for_all(vars, base, f)` | Calls `f` for every 0/1 assignment of `vars` (at most 16 variables, so at most 65,536 cases), stopping at the first `false`. |
| `input_pins(cell)` | Names of the cell's input pins, in order. |
| `parse_opt(text)` | Parses a function, or returns nothing if it is empty or invalid. |
| `find_logic_cell(lib, n, truth)` | Finds a one-output combinational cell with `n` inputs whose truth table equals `truth`, e.g. an AND2 is `0b1000`. |

```mermaid
flowchart TD
  S(["Start: find_logic_cell(lib, n_inputs, truth)"]) --> A["found = empty; c = first cell"]
  A --> L{"cell c<br/>left?"}
  L -->|Yes| B{"combinational, n inputs,<br/>one output with a function?"}
  B -->|No| NX["c = next cell"]
  B -->|Yes| C["m = 0, match = true"]
  C --> CL{"m < 2^n and<br/>match?"}
  CL -->|Yes| D["match = (eval(function, inputs = bits of m)<br/>equals bit m of truth); m = m + 1"]
  D --> CL
  CL -->|No| M{"match?"}
  M -->|Yes| K["add c to found"] --> NX
  M -->|No| NX
  NX --> L
  L -->|No| F{"found<br/>empty?"}
  F -->|Yes| N[/"return nullptr"/]
  F -->|No| G["sort: smallest drive first (X0, then X1 or _1),<br/>then shorter name, then alphabetical"]
  G --> H[/"return the first cell,<br/>its input pin order and output pin"/]
  N & H --> E(["End"])
```
