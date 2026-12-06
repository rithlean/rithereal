# Sky130 HD: rith scan through OpenROAD

A reproducible check that a rith scan-inserted netlist goes through an open
place-and-route flow and comes out still testable.

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release && cmake --build build
flows/sky130/run.sh                       # results in ./sky130_out
```

| Step | Tool | What happens |
|---|---|---|
| 1 | Yosys | RTL to a flat Sky130 HD netlist with plain flops (`synth.tcl`) |
| 2 | rith `scan` | mux-D scan (`dfxtp` to `sdfxtp`), mission-mode and shift checks, DEF `SCANCHAINS` (`--def-order ordered`), STIL protocol |
| 3 | OpenROAD | floorplan, taps, PDN, `read_def -incremental` of the chains, global placement, `scan_opt` (placement-aware reorder and restitch), CTS, setup and hold repair, global and detailed routing, fill (`pnr.tcl`) |
| 4 | rith | on the routed netlist: `chains` (still shifts), `equiv` against the synthesized netlist with `test_se=0`, `atpg --faults pins` with STIL and a Verilog testbench |

`summary.txt` lists the numbers and six PASS/FAIL checks; the script exits 1 if
any fails. The patterns must come from the routed netlist (step 4), because
`scan_opt` changes the chain order.

Yosys, OpenROAD and the Sky130 HD platform files come from the
OpenROAD-flow-scripts Docker image, pinned by digest in `run.sh` (`ORFS_IMAGE`
overrides it). With the tools installed locally instead:
`USE_DOCKER=0 ORFS=/path/to/OpenROAD-flow-scripts flows/sky130/run.sh`.

Other designs: `RTL="a.v b.v" TOP=top CLK=clk CLK_PERIOD=10 UTIL=35 CHAINS=2 flows/sky130/run.sh`.
The default design is `gcd` from OpenROAD-flow-scripts (copied from the image at
run time, not stored here).

## Result (gcd, 2026-12-03)

```
scan flops / chains                 35 / 1
scan wire, rith order (um)          753.1
scan wire, after scan_opt (um)      520.3 (-31%)
routing DRC violations              0
worst setup / hold slack (ns)       5.30 / 0.05   (10 ns clock)
ATPG on routed netlist              38 patterns, test coverage 99.73%
                                    (DS 2126, DI 70, UD 22, AU 0, ND 6)
```

## Notes on OpenROAD

- OpenROAD reads each `FLOATING` cell as its own scan list, and `scan_opt`
  only reorders a chain held as one list (warning DFT-0022). rith's default DEF
  stays `FLOATING` (what Innovus and ICC2 expect); `--def-order ordered` writes
  one `ORDERED` list per chain, which is also what OpenROAD itself writes.
- OpenROAD's `write_def` drops the `PARTITION` name; with one clock domain per
  chain (rith never mixes clocks in a chain) this loses nothing.
- The routed netlist has fill and tap cells that are not in the Liberty file.
  rith ignores instances that have no connections and no Liberty model, with a
  warning.
