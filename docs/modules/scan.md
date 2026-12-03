# Scan insertion

Files: `include/rith/scan.hpp`, `src/scan.cpp`, `src/scan_out.cpp`

[Back to the index](../README.md) · [Architecture](../architecture.md)

## What it is for

Scan insertion makes every flop loadable and readable by the tester. Each normal
flop is swapped for a **mux-D scan flop**: the same flop with a small multiplexer in
front of D. When scan enable (`test_se`) is 0 the flop works as before (mission
mode). When it is 1 the flop takes its value from the scan input (SI) instead, and
the flops, linked Q to SI, form a shift register (a **scan chain**).

```mermaid
flowchart LR
  SI["test_si1<br/>(new input)"] --> F1["SDFF 1<br/>SI from test_si1"]
  F1 -->|"Q to SI"| F2["SDFF 2"]
  F2 -->|"Q to SI"| F3["SDFF 3"]
  F3 -->|"Q"| SO["test_so1<br/>(new output)"]
  SE["test_se<br/>(new input)"] -.-> F1 & F2 & F3
  CLK["clock port"] -.-> F1 & F2 & F3
```

`insert_scan()` edits a [`Design`](design.md) in place and returns a `ScanResult`
listing the chains, which flops were left off and why, and which cells were swapped.
Two checks then confirm the result by simulation, and `scan_out.cpp` writes files
for other tools.

## The whole pass

```mermaid
flowchart TD
  S(["Start: insert_scan(design, lib, cfg)"]) --> E1[["elaborate the design to a Netlist<br/>(to know the flops and clocks)"]]
  E1 --> S1[["Step 1: for each flop instance, find its scan cell<br/>and clock domain, or exclude it"]]
  S1 --> Q{"any usable<br/>flops?"}
  Q -->|No| W["add warning: no flops can go on a chain"] --> R
  Q -->|Yes| S2[["Step 2: decide how many chains each domain gets"]]
  S2 --> S3["Step 3: check the new port names are free;<br/>create or reuse the scan enable port"]
  S3 --> S4[["Step 4: cut each domain into balanced chains;<br/>swap cells, wire SI, SE and Q"]]
  S4 --> R[/"return ScanResult"/]
  R --> E(["End"])
```

### Step 1: is this flop usable, and which domain is it in?

```mermaid
flowchart TD
  S(["Start: step 1"]) --> A["i = first instance that elaborated to a flop"]
  A --> L{"instance i<br/>left?"}
  L -->|No| E(["End"])
  L -->|Yes| B{"cell is in<br/>the library?"}
  B -->|"No (Yosys generic flop)"| X1["exclude: map to a cell library first"]
  B -->|Yes| C["note which outputs this instance uses (Q, QN ...)"]
  C --> D{"cell + outputs<br/>seen before?"}
  D -->|Yes| F["reuse the cached answer"]
  D -->|No| D1[["find_scan_equivalent(lib, cell, used outputs);<br/>find_tap: the output carrying the state"]] --> F
  F --> G{"scan cell and<br/>tap found?"}
  G -->|No| X2["exclude: no scan equivalent,<br/>or no output carries the state"]
  G -->|Yes| H{"clock pin<br/>connected?"}
  H -->|No| X3["exclude: clock not connected"]
  H -->|Yes| I["c = clock net"]
  I --> I1{"c is a Buf<br/>or Not?"}
  I1 -->|Yes| I2["c = its input; a Not flips the edge"] --> I1
  I1 -->|No| J{"c is an<br/>input port?"}
  J -->|No| X4["exclude: gated or generated clock"]
  J -->|Yes| K["add to domain (clock port, edge)"]
  X1 & X2 & X3 & X4 & K --> N["i = next instance"]
  N --> L
```

Grouping by clock **and** edge means each chain is clocked by one clock on one edge,
so chains never need lockup latches.

### Step 2: how many chains per domain

```mermaid
flowchart TD
  S(["Start: step 2, every domain has 1 chain"]) --> B{"--chains N<br/>given?"}
  B -->|Yes| C{"N >= number<br/>of domains?"}
  C -->|No| X["throw: each domain needs its own chain"] --> EX(["End: error"])
  C -->|Yes| D["extra = N - number of domains"]
  D --> DL{"extra > 0?"}
  DL -->|Yes| D1{"a domain with more flops<br/>than chains?"}
  D1 -->|No| W["warning: made fewer chains"] --> E(["End"])
  D1 -->|Yes| D2["give one more chain to the domain<br/>whose chains are longest; extra = extra - 1"]
  D2 --> DL
  DL -->|No| E
  B -->|No| F{"--max-length L<br/>given?"}
  F -->|Yes| G["chains = ceil(flops / L) for each domain"] --> E
  F -->|No| E
```

### Step 3: ports

- `test_si<k>` and `test_so<k>` must not exist yet (error naming the option to
  change: `--si-prefix`, `--so-prefix`).
- If `test_se` already exists as a one-bit input it is reused (with a warning);
  otherwise it is added.
- If a scan cell needs an **active-low** scan enable, one inverter cell from the
  library makes `test_se_n` on first use (`find_inverter` prefers cells named INV).

### Step 4: stitch

```mermaid
flowchart TD
  S(["Start: step 4"]) --> A["k = 0; take the first domain and its first chain"]
  A --> CL{"chain<br/>left?"}
  CL -->|No| E(["End"])
  CL -->|Yes| B["k = k + 1; length = flops / chains,<br/>+ 1 for the first (flops mod chains) chains"]
  B --> C["prev = new input port test_si(k); j = 1"]
  C --> DL{"j <= length?"}
  DL -->|Yes| D["f = next flop of the domain (file order)"]
  D --> F{"already the<br/>scan cell?"}
  F -->|Yes| F1["restitch: remember its old scan enable<br/>(input port: held inactive in checks;<br/>logic: warning)"]
  F -->|No| F2["swap the cell type to the scan cell"]
  F1 & F2 --> H["connect SI = prev,<br/>SE = test_se (or test_se_n)"]
  H --> I{"tap output pin<br/>connected?"}
  I -->|No| I1["connect it to a fresh net"] --> K
  I -->|Yes| K["record the ScanCell; prev = tap net;<br/>j = j + 1"]
  K --> DL
  DL -->|No| L["new output port test_so(k) = assign from prev"]
  L --> M["take the next chain (or the next domain's first)"]
  M --> CL
```

If a cell has no Q and the chain leaves by QN, the cell is marked `inverting`.
`ScanChain::inverted()` tells whether the scan-out sees the scan-in data inverted
overall.

## Finding scan cells by function

### `find_scan_pins(cell)`: is this a mux-scan flop, and which pins are SI and SE?

```mermaid
flowchart TD
  S(["Start: find_scan_pins(cell)"]) --> B{"ff group with a<br/>parsable next_state?"}
  B -->|No| N[/"return: not a scan cell"/]
  B -->|Yes| C["SI candidates: signal_type test_scan_in,<br/>else names SI, SCD, TI, SDI, ..."]
  C --> D["SE candidates: signal_type test_scan_enable,<br/>else names SE, SCE, TE, SEN, ..."]
  D --> F["take the first (SI, SE, level) combination;<br/>level = active high, then active low"]
  F --> FL{"combination<br/>left?"}
  FL -->|No| N
  FL -->|Yes| G{"SE active: next state = SI<br/>for every other input and state?"}
  G -->|No| NX["next combination"]
  G -->|Yes| H{"SE inactive: flipping SI<br/>never changes the next state?"}
  H -->|No| NX
  H -->|Yes| Y[/"return ScanPins: si, se, level"/]
  NX --> FL
  N & Y --> E(["End"])
```

The names only suggest candidates; the truth-table test decides. That is how
active-low scan enables and unusual pin names work.

### `find_scan_equivalent(lib, flop)`: which scan cell can replace this flop?

```mermaid
flowchart TD
  S(["Start: find_scan_equivalent(lib, f, used outputs)"]) --> B{"f itself is<br/>a scan cell?"}
  B -->|Yes| Y0[/"return f with its own scan pins"/]
  B -->|No| A["best = none; s = first library cell (name order)"]
  A --> L{"cell s<br/>left?"}
  L -->|Yes| D{"s is a flop<br/>with scan pins?"}
  D -->|No| NX["s = next cell"]
  D -->|Yes| F{"other inputs (without SI, SE)<br/>exactly f's inputs?"}
  F -->|No| NX
  F -->|Yes| G{"clear / preset present<br/>on both or on neither?"}
  G -->|No| NX
  G -->|Yes| H{"mission mode (SE off, SI = 0):<br/>same next state, clock, clear, preset<br/>and used outputs, for every input and state?"}
  H -->|No| NX
  H -->|Yes| I{"name closer to f than best?<br/>(edit distance)"}
  I -->|Yes| I1["best = s"] --> NX
  I -->|No| NX
  NX --> L
  L -->|No| Z[/"return best (or nothing)"/]
  Y0 & Z --> E(["End"])
```

`find_tap(cell, used)` picks the output pin that carries the state, preferring one the
instance already uses, so stitching adds no new net: a used Q, then a used QN (marked
inverting), then an unused Q, then an unused QN. This is what Design Compiler does when a
flop only has QN connected, and it keeps flop names stable for `rith equiv`.

## Checking the result

### `verify_mission_mode(before, after, result)`

```mermaid
flowchart TD
  S(["Start: verify_mission_mode(before, after, result)"]) --> B["pair flops by instance (flop_of_instance)"]
  B --> B1{"every old flop and<br/>every old output still there?"}
  B1 -->|No| X[/"return: fail, what is missing"/]
  B1 -->|Yes| C["observation points: every output,<br/>every flop's next state; blk = 1"]
  C --> D{"blk <= blocks?"}
  D -->|Yes| F["same random values on shared inputs and paired flops;<br/>old scan enables held inactive; test_se = 0;<br/>scan-in ports and new flops random"]
  F --> G[["simulate both netlists"]]
  G --> H{"any observation<br/>point differs?"}
  H -->|Yes| XF[/"return: fail, mission mode differs at ..."/]
  H -->|No| D1["blk = blk + 1"] --> D
  D -->|No| OK[/"return: ok"/]
  X & XF & OK --> E(["End"])
```

The TPI command reuses this check with the test point enable in place of `test_se`.

### `verify_shift(after, result)`

```mermaid
flowchart TD
  S(["Start: verify_shift(after, result)"]) --> B["for each chain: scan-in, scan-out, flop order,<br/>inversion before each cell"]
  B --> C["random start state in every flop; t = 0"]
  C --> D{"t <= longest chain + 2?"}
  D -->|No| OK[/"return: ok"/]
  D -->|Yes| F["random values on all inputs, test_se = 1;<br/>remember what entered each scan-in"]
  F --> G[["simulate"]]
  G --> H{"every cell j (t > j) holds the scan-in<br/>value from t - 1 - j cycles ago?"}
  H -->|No| X1[/"return: fail, cell j lost the shifted data"/]
  H -->|Yes| I{"t >= length: scan-out = scan-in<br/>from 'length' cycles ago?"}
  I -->|No| X2[/"return: fail, scan-out mismatch"/]
  I -->|Yes| J["clock: every flop takes its D value;<br/>t = t + 1"]
  J --> D
  OK & X1 & X2 --> E(["End"])
```

Because the other inputs are random every cycle, this also proves the shift path
does not depend on them.

## Output files (`scan_out.cpp`)

| Function | File | Contents |
|---|---|---|
| `write_scan_report` | text report | scan enable, chain count and lengths, clock and edge per chain, cell swaps, flops left off and why, warnings, chain order |
| `write_def_scanchains` | DEF 5.8 | a `SCANCHAINS` section: per chain a `PARTITION` (clock and edge), start pin, cell list with IN and OUT pins, stop pin. The list is `FLOATING` by default (Innovus, ICC2 reorder within it); `DefOrder::Ordered` (`--def-order ordered`) writes one `ORDERED` list, the form OpenROAD's `scan_opt` reorders. See [flows/sky130](../../flows/sky130/README.md). |
| `write_stil_protocol` | STIL 1.0 | signals, signal groups, scan structures (length, inversion, cells), a 100 ns timing table, `capture`, `capture_<clk>` and `load_unload` procedures, `test_setup` macro |
| `write_tessent_dofile` | Tessent dofile | `add_clocks`, constrain `test_se` to 0, `add_scan_groups`, `add_scan_chains` |
| `write_tessent_testproc` | Tessent test procedures | timeplate, `test_setup`, `shift`, `load_unload` with `apply shift <longest>` |

```mermaid
flowchart LR
  R["ScanResult + Design"] --> RP["write_scan_report"] --> F1["scan.rpt"]
  R --> DEF["write_def_scanchains"] --> F2["scan.def"]
  R --> STIL["write_stil_protocol"] --> F3["scan.spf"]
  R --> TD["write_tessent_dofile"] --> F4["prefix.dofile"]
  R --> TP["write_tessent_testproc"] --> F5["prefix.testproc"]
```

The STIL and Tessent files have not yet been tried in the commercial tools.
