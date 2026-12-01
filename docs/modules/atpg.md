# Test generation (ATPG)

Files: `include/rith/atpg.hpp`, `src/atpg.cpp`

[Back to the index](../README.md) · [Architecture](../architecture.md)

## What it is for

Random patterns detect most faults cheaply, but some faults need one very specific
input combination. **ATPG** (automatic test pattern generation) works out such a
pattern for one target fault at a time, or proves that none exists. A fault with no
test is **redundant**: the logic around it can never show the difference.

The module has three parts:

1. `Podem`: generates a test for one fault with the PODEM algorithm.
2. `SatTestGenerator`: the same job as a SAT problem, for the faults PODEM gives up on.
3. `run_atpg`: the whole flow for a netlist: PODEM for each fault, with dynamic
   compaction, SAT for what PODEM aborts, then reverse-order compaction. An optional
   random phase can come first.

Everything works in the [full-scan view](../README.md#words-used-on-these-pages):
inputs and flops are what the tester sets, outputs and flop D inputs are what it reads.

## Five values: good and faulty machine together

PODEM simulates two copies of the circuit at once: the **good** machine and the
**faulty** one (with the fault injected). Each net holds a pair of three-valued
values (0, 1 or X for "not decided yet"):

| Pair (good, faulty) | Name | Meaning |
|---|---|---|
| (0, 0) / (1, 1) | 0 / 1 | same in both machines |
| (1, 0) | D | the fault effect: good 1, faulty 0 |
| (0, 1) | D' | the fault effect the other way round |
| anything with an X | X | not settled yet |

A fault is **detected** when some output or flop input holds D or D'.

## The PODEM loop (`Podem::Impl::run`)

PODEM (Goel, 1981) only ever makes decisions on **inputs and scan flops**. Every other
value follows by simulation. That keeps the search small: at most two choices per input.

```mermaid
flowchart TD
  S(["Start: generate(fault)"]) --> A["setup: every source X; fault cone;<br/>apply fixed and held inputs; imply"]
  A --> D{"D or D' at an output<br/>or flop input?"}
  D -->|Yes| OK[/"return: detected, with the test cube"/]
  D -->|No| O[["objective(): is a test still possible?"]]
  O --> O1{"objective<br/>found?"}
  O1 -->|"Yes: (net, value)"| B[["backtrace() to an unassigned input"]]
  B --> AS["assign the input; push the decision;<br/>imply (event-driven 3-valued simulation)"]
  AS --> D
  O1 -->|No| BT{"a decision on the stack<br/>not yet flipped?"}
  BT -->|No| RED[/"return: redundant (every choice tried)"/]
  BT -->|Yes| LIM{"backtrack limit<br/>reached?"}
  LIM -->|Yes| AB[/"return: aborted"/]
  LIM -->|No| FL["pop flipped decisions (back to X);<br/>flip the newest one; imply"]
  FL --> D
  OK & RED & AB --> E(["End"])
```

A test is no longer possible (and PODEM backtracks) when:

- the fault site already holds the stuck value, so the fault can never be excited; or
- the fault is excited but the **D-frontier** is empty: no gate with D or D' on an
  input still has an open output; or
- no D-frontier gate has an **X-path**: a path of still-open nets to an output.

All three tests are exact under three-valued simulation, so when every choice has been
tried the fault really is redundant.

### Objective (`objective`)

```mermaid
flowchart TD
  S(["Start: objective()"]) --> B{"good value at<br/>the fault site?"}
  B -->|"= stuck value"| N[/"return: no test possible"/]
  B -->|X| EX1[/"return: excite, site = NOT stuck"/]
  B -->|"= NOT stuck"| F["D-frontier: gates with an effect on an input<br/>and an open output"]
  F --> G["keep the gates with an X-path to an output"]
  G --> H{"any left?"}
  H -->|No| N
  H -->|Yes| I["pick the one with the lowest SCOAP CO"]
  I --> J[/"return: propagate, set an X side input<br/>to the gate's non-controlling value"/]
  N & EX1 & J --> E(["End"])
```

Non-controlling values: 1 for AND/NAND, 0 for OR/NOR. For XOR any value passes the
effect, so the easier one by SCOAP is asked for. For a MUX with the effect on a data
input, the select is set to pick that input.

### Backtrace (`backtrace`)

Backtrace walks from the objective back to an input, choosing one unassigned fan-in
at each gate and flipping the wanted value through inverting gates. The choice follows
Goel's rule with [SCOAP](testability.md) controllability:

| Situation | Example | Choose |
|---|---|---|
| every input must get the value | AND output 1 | the **hardest** input (largest CC) first, to fail fast |
| any one input will do | AND output 0 | the **easiest** input (smallest CC) |
| XOR / XNOR | | the easiest input; wanted value adjusted by the parity of the set inputs |
| MUX | | the select if a data input already has the value, else a data input |

## SOCRATES learning and unique sensitization

Plain PODEM only notices a dead end when simulation shows it. SOCRATES (Schulz,
Trischler and Sarfert, 1988) adds reasoning about values that **every** test must
have, called **necessary assignments**, so many dead ends, and many redundant
faults, are found without searching. `PodemConfig::learning` turns this on (the
default); `rith atpg --plain` turns it off for comparison.

```mermaid
flowchart TD
  S(["Start: generate(fault) with learning"]) --> L0{"static learning<br/>done for this netlist?"}
  L0 -->|No| SL["once: for each net n and value v, closure(n = v);<br/>keep contrapositives m = !w => n = !v"] --> SU
  L0 -->|Yes| SU["static unique sensitization:<br/>site = NOT stuck, plus non-controlling side inputs<br/>of every post-dominator of the fault"]
  SU --> C1{"closure<br/>conflicts?"}
  C1 -->|Yes| RED[/"return: redundant, no search needed"/]
  C1 -->|No| D{"fault effect at an output<br/>or flop input?"}
  D -->|Yes| OK[/"return: detected"/]
  D -->|No| CHK{"a necessary assignment<br/>contradicted by simulation?"}
  CHK -->|Yes| BT[["backtrack (as in plain PODEM)"]]
  CHK -->|No| DU["dynamic unique sensitization: common post-dominators<br/>of the live D-frontier, their side inputs; closure"]
  DU --> C2{"conflict?"}
  C2 -->|Yes| BT
  C2 -->|No| OBJ["objective: an open necessary assignment, hardest first;<br/>else the usual frontier objective"]
  OBJ --> AS[["backtrace, assign, imply"]] --> D
  BT --> BT1{"search<br/>exhausted?"}
  BT1 -->|"Yes, no limit hit"| RED
  BT1 -->|"Yes, limit hit"| AB[/"return: aborted"/]
  BT1 -->|No| D
  RED & OK & AB --> E(["End"])
```

### The implication engine (`Implicator::closure`)

Starting from a few required values (good machine), it adds what they force:

| Direction | Rule | Example |
|---|---|---|
| backward | an uncontrolled output needs every input non-controlling | AND = 1 needs all inputs 1 |
| backward | a controlled output with one input left open needs that one controlling | AND = 0, other inputs 1: the last is 0 |
| backward | XOR with one input open | value from the parity |
| forward | inputs that fix a gate fix its output | an AND input 0 makes the output 0 |
| learned | a stored implication fires | m = 0 => n = 1 |

If a net would need both 0 and 1, the required values are inconsistent: no test
exists below the current decisions. The closure stops after 2000 values; stopping
early only means fewer conclusions, never a wrong one.

### Post-dominators

A gate *d* post-dominates *x* when every path from *x* to an output or flop input
goes through *d*. They are computed once per netlist with the
Cooper-Harvey-Kennedy intersection on the gate graph plus a sink that every observed
net feeds. If the fault effect must pass *d*, then *d*'s side inputs that the fault
cannot reach must hold the non-controlling value.

### Checking it

Learning and pruning must never lose a test. The tests run the brute-force
comparison twice (plain and with learning), and check every learned implication
against exhaustive simulation of c17, s27 and 150 random circuits.

## SAT for the faults PODEM aborts (`SatTestGenerator`)

PODEM with learning still gives up on some faults, mostly redundant ones inside XOR
trees: proving there is no test needs reasoning that direct implications cannot do.
For those, the question "is there an input assignment that detects this fault?" is
written as a Boolean formula and handed to a SAT solver (Larrabee, 1992). The solver
is rith's own (`include/rith/sat.hpp`), a small CDCL solver in the style of MiniSat:
watched literals, learned clauses, VSIDS, restarts. No outside library is needed.

```mermaid
flowchart TD
  S(["Start: SatTestGenerator::generate(fault, conflict limit)"]) --> C["fault cone: the fault gate and everything it feeds,<br/>up to outputs and flop inputs"]
  C --> SP["good support: everything feeding the cone or the site"]
  SP --> G["good machine: a variable per net in the support,<br/>clauses for each gate"]
  G --> FM["faulty machine: a variable per net in the cone,<br/>the stuck value at the fault"]
  FM --> EXC["excitation: good value at the site = NOT stuck;<br/>held inputs as unit clauses"]
  EXC --> P["path variables d(x): good(x) differs from faulty(x),<br/>passed to a fanout unless x is observed"]
  P --> R[["CDCL solver"]]
  R --> Q{"result?"}
  Q -->|satisfiable| T[/"return: detected, cube = the model's input values"/]
  Q -->|unsatisfiable| RED[/"return: redundant (a proof)"/]
  Q -->|conflict limit| AB[/"return: aborted"/]
  T & RED & AB --> E(["End"])
```

Outside the cone the faulty machine equals the good one, so it needs no variables.
The path variables are not needed for correctness, but they guide the solver along
one route to an output and make it much faster (the "active path" idea of TEGUS).

Gate clauses (Tseitin): AND, NAND, OR and NOR use the usual n+1 clauses; XOR and XNOR
with more inputs become a chain of two-input XORs with helper variables; MUX uses six
clauses.

Only faults PODEM aborted reach SAT, with a limit of 10,000 conflicts each
(`--sat-conflicts N`, `--no-sat` to skip). Each SAT pattern is fault-simulated like
a PODEM pattern and must detect its fault.

## The whole flow (`run_atpg`)

```mermaid
flowchart TD
  S(["Start: run_atpg(netlist, cfg)"]) --> FL["collapsed fault list"]
  FL --> R0{"--random N<br/>> 0?"}
  R0 -->|Yes| R1["random phase: keep patterns that first detect a fault"] --> P0
  R0 -->|No| P0["f = first undetected fault"]
  P0 --> PL{"undetected fault<br/>left?"}
  PL -->|Yes| P[["PODEM on f"]]
  P --> Q{"outcome?"}
  Q -->|redundant| MR["mark redundant"] --> PN
  Q -->|aborted| MA["leave for SAT"] --> PN
  Q -->|detected| M["dynamic compaction: up to --merge more faults<br/>with PODEM inside the test's X bits"]
  M --> X["fill the remaining X bits at random"]
  X --> SIM[["fault-simulate the test (drops every fault it detects)"]]
  SIM --> CK{"every fault it was<br/>built for detected?"}
  CK -->|No| ERR["record an internal error"] --> PN
  CK -->|Yes| PN["f = next undetected fault"]
  PN --> PL
  PL -->|No| ST0["a = first fault PODEM aborted<br/>that no pattern has detected"]
  ST0 --> SL{"aborted fault<br/>left?"}
  SL -->|Yes| ST[["SAT on a"]]
  ST --> SQ{"outcome?"}
  SQ -->|redundant| SR["mark redundant (proved)"]
  SQ -->|detected| SD["grow and fill the test the same way;<br/>fault-simulate it"]
  SQ -->|aborted| SA["stays aborted"]
  SR & SD & SA --> SN["a = next aborted fault"] --> SL
  SL -->|No| CP{"compaction<br/>on?"}
  CP -->|Yes| C["reverse-order compaction: replay newest first,<br/>keep only patterns that detect something new"] --> Z
  CP -->|No| Z[/"return AtpgResult: patterns, counts,<br/>status per fault, errors"/]
  Z --> E(["End"])
```

## Dynamic compaction

Each test PODEM or SAT finds for its target fault leaves most bits as don't cares.
Before those are filled, `run_atpg` tries to detect more faults with the same test
(Goel and Rosales, "Test generation and dynamic compaction of tests", ITC 1979):

1. Take the next undetected fault that no test is already aimed at, starting after the
   target in fault-list order, and run PODEM with `PodemConfig::fixed` set to the test.
   The fixed bits are assigned before the search starts, so PODEM can only set the X
   bits. A small backtrack limit (`--merge-backtracks`, default 20) keeps a failed try
   cheap.
2. If PODEM finds a test, it keeps every fixed bit and detects both faults whatever the
   remaining X bits are, so it replaces the test. The fault is added to the test's
   targets.
3. Stop after `--merge` tries (default 200; 0 turns merging off), then fill the X bits
   with random values. The random fill catches more faults by chance.

Every test is fault-simulated right away, so the next target is never a fault the last
test already caught. Failing inside a fixed test proves nothing about the fault, so
PODEM reports Aborted there, never Redundant.

The effect on pattern count (same coverage, every run 0 aborted):

| Circuit | Before: random phase, one fault per test | Dynamic compaction |
|---|---|---|
| c2670 | 128 | 91 |
| c7552 | 278 | 137 |
| s1423 | 86 | 41 |
| s5378 | 280 | 135 |
| s9234 | 473 | 168 |
| s13207 | 522 | 262 |
| s15850 | 493 | 173 |
| s35932 | 72 | 36 |
| s38417 | 1,047 | 152 |
| s38584 | 793 | 239 |
| b14 | 1,080 | 786 |
| b15 | 842 | 607 |

Run time goes up (s38417: 0.9 s to 7.6 s; b14: 10 s to 65 s), since most tries fail.
Two circuits get worse: c499 (56 to 66) and c1355 (90 to 104), XOR trees where random
patterns are unusually good.

The random phase now hurts more than it helps: its patterns each detect few faults that
merging would have packed together, so it is off by default. It can still be faster on
very large designs (`--random 4096`).

**Coverage** is detected faults over all faults. **Efficiency** is detected plus
proved-redundant faults over all faults: it says how much of the work ATPG finished.
Both are reported on uncollapsed faults.

## Fault classes as TetraMAX reports them (`classify_faults`)

With `--faults pins`, `rith atpg` also prints TetraMAX's classes, in uncollapsed
faults, and its test coverage:

| Class | rith puts here |
|---|---|
| DS (detected by simulation) | detected by a capture pattern, the chain test, the reset test, or while shifting the patterns ([STIL](stil.md)) |
| DI (detected by implication) | clock pins and clock ports of cells on a traced chain: if one were stuck, shifting would fail |
| UD (undetectable) | proved redundant with no held input; tie-offs; logic no output or flop sees |
| AU (ATPG untestable) | proved untestable only with the held inputs (`--tie`, scan enable off in capture): SAT checks each such fault again without them |
| ND (not detected) | aborted; pins no cell function reads |

**Test coverage** is (DS + DI) / (all − UD), TetraMAX's default (no credit for AU or
partly detected faults). **Fault coverage** is (DS + DI) / all.

```
faults        4603 collapsed, 14866 on cell pins and ports (each gate is a cell)
classes       DS 14682, DI 0, UD 184, AU 0, ND 0 (TetraMAX classes, 14866 faults)
test coverage 100.00% (DS + DI over all but UD), fault coverage 98.76%
```

How close this is to TetraMAX: the classes are the same idea, not the same algorithm.
TetraMAX finds some UD faults structurally (tied, blocked) and others by ATPG, and
decides AU with its own constraint handling; rith decides by proof (PODEM or SAT) with
and without the held inputs. An async reset pin stuck on is found by the capture
patterns and the chain test; stuck off, by the STIL reset test.

## Held inputs

`AtpgConfig::hold` (`rith atpg --tie NAME=0|1`) fixes inputs at a value in every
pattern: scan enable off during capture, resets inactive, test-mode pins. PODEM starts
with those inputs already set, so it never decides on them; the SAT formula gets a unit
clause for each; random patterns get the values too. A test is found exactly when one
exists with those values (checked against brute force on 120 random circuits). With
`--stil` the scan enable is held off automatically; see [STIL patterns](stil.md).
`rith atpg` also holds every asynchronous reset input off (`async_inputs`), unless a
`--tie` names it; a reset that comes from logic rather than an input gets a warning.

## Choices the paper leaves open

These are documented in the header and kept stable so traces are reproducible:

- D-frontier gate: the one with an X-path and the lowest SCOAP CO, ties by gate id.
- XOR backtrace: the easiest unassigned input, value from the parity of set inputs.
- Each decision is flipped once at most (a complete search); `backtrack_limit` caps
  the number of flips, after which the fault is aborted, not called redundant.

## Checking it

`rith atpg x.bench --trace "n12 SA0"` prints every step (objective, backtrace,
backtrack) for one fault, for reading next to the paper.

The [tests](tests.md) compare PODEM with brute force: on every fault of c17, s27 and
150 random circuits with every gate type, PODEM with no backtrack limit must say
detected exactly when some input assignment detects the fault, and its cube must
detect it whatever the X bits are set to. The SAT engine gets the same check on
300 random circuits, and the check was tried with four deliberate bugs in the
encoding (no excitation, half of the difference clause, half of the MUX, no
observation stop): each one makes it fail.

## Known limits

- Merging is greedy: it picks extra faults in fault-list order. Smarter choices (faults
  near the bits already set, or faults that conflict with few others) can save more
  patterns. Run time grows with `--merge`.

- A fault that is too hard for both PODEM and SAT within their limits stays aborted.
- The SAT formula is built from scratch for each fault; incremental solving would be
  faster on large designs.
- PODEM runs on one thread; only fault simulation uses several.
- Patterns are written as plain text (`-o`) or as [STIL](stil.md) for a scan netlist (`--stil`).
