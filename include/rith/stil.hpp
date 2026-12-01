// SPDX-License-Identifier: Apache-2.0
// Test patterns as STIL (IEEE 1450-1999), for a full-scan netlist whose scan
// chains have been traced (chains.hpp).
//
// Each pattern is written the way testers and other DFT tools expect:
//
//   load_unload   scan enable on; shift the cube's flop values in through the
//                 scan-in ports while the previous pattern's captured values
//                 are shifted out and compared at the scan-out ports
//   capture       scan enable off; force the cube's input values, measure every
//                 output, pulse the clocks once so the flops capture
//
// A chain test (flush) comes first: 0011 0011 ... and then its inverse shifted
// through every chain with no capture, each compared at scan-out on the next
// unload. It shows a
// broken chain before any pattern depends on it, and it detects faults on the
// scan paths that capture patterns cannot (scan enable is off in capture).
// With asynchronous resets (StilConfig::resets) a reset test comes next.
//
// Expected values come from a good-machine simulation of the same netlist.
// Shift order: the first character of a scan-in string is shifted first, so it
// ends in the cell next to scan-out; the first character of a scan-out string
// is the cell next to scan-out. Chains shorter than the longest are padded:
// leading 0s on scan-in (they fall out at scan-out), trailing Xs on scan-out.
#pragma once

#include <iosfwd>
#include <map>
#include <string>
#include <vector>

#include "rith/atpg.hpp"
#include "rith/chains.hpp"
#include "rith/fault.hpp"
#include "rith/netlist.hpp"

namespace rith {

struct StilConfig {
  std::string se_port;              // scan enable input
  bool se_active_high = true;
  std::map<std::string, bool> hold; // inputs held at a value in shift and capture (resets, test mode)
  std::vector<std::string> cell_names;  // optional, per gate id: the name for ScanCells (instance name)
  std::string period = "100ns";
  bool chain_test = true;           // start with the flush pattern
  // Inputs that drive asynchronous clears and presets (async_inputs), with the
  // value that keeps them off; they belong in `hold` too. A reset test follows
  // the chain test: load every reset flop with the opposite of its reset value,
  // turn the resets on with the clocks off (the "capture" procedure, no pulse),
  // and unload the reset values.
  std::map<std::string, bool> resets;
};

struct StilSummary {
  std::size_t patterns = 0, chains = 0, longest = 0, clocks = 0;
  bool reset_test = false;
  std::size_t tester_cycles = 0;  // shift and capture cycles, test_setup included
};

// The faults among `faults` that the chain test detects, found by sequential
// fault simulation of exactly the cycles the STIL file applies (test_setup,
// the two flush loads, their unloads), in three-valued logic with every flop unknown
// at power-up: a fault counts only if some compare at scan-out differs for
// every power-up state. 64 faults are simulated at once.
std::vector<char> chain_test_detects(const Netlist& nl, const TraceResult& chains, const StilConfig& cfg,
                                     const std::vector<Fault>& faults);

// The faults among `faults` that the whole STIL file detects: the same
// sequential three-valued simulation, over every cycle write_stil_patterns
// writes for these patterns (test_setup, the chain test, then each pattern's
// load with its scan data, its capture with the inputs forced and outputs
// measured, and the unloads). Inputs keep their last forced value while
// shifting, as on a tester. This credits faults that only show while shifting
// real pattern data, such as a stuck scan enable pin on one cell, as TetraMAX
// does. Costs one simulation of the whole file per 63 faults.
std::vector<char> stil_detects(const Netlist& nl, const TraceResult& chains, const StilConfig& cfg,
                               const std::vector<TestCube>& patterns, const std::vector<Fault>& faults);

// Every cycle a STIL file applies, as data: write_stil_patterns and
// write_verilog_testbench both print it, so the two always agree.
struct ScanStep {
  enum Kind { Load, Capture } kind = Load;
  // Load (the "load_unload" procedure, `longest` shift cycles): per chain, the
  // scan-in characters (0/1, the first shifted first) and the expected scan-out
  // (H/L/X, the first is the cell next to scan-out).
  std::string label;    // "chain test 1", "reset test", "pattern 7", "end"
  std::string unloads;  // the step whose data this load shifts out; empty when nothing is known
  std::vector<std::string> si, so;
  // Capture: inputs forced (0/1 per input, in Netlist::inputs() order) and
  // outputs measured (H/L per output), then a clock pulse unless `pulse` is
  // false (the reset test).
  bool pulse = true;
  std::string pi, po;
};

struct ScanProgram {
  std::vector<std::string> pi_names, clk_names, po_names;  // every input; the clocks among them; every output
  std::size_t longest = 0;
  std::vector<ScanStep> steps;  // after test_setup, in order
  StilSummary summary;
};

// The test program the STIL file holds: the chain test, the reset test, each
// pattern's load and capture, and the final unload. Throws as write_stil_patterns.
ScanProgram scan_program(const Netlist& nl, const TraceResult& chains, const std::vector<TestCube>& patterns,
                         const StilConfig& cfg);

// Throws std::runtime_error when the netlist cannot be tested through its
// chains as they are: flops on no chain, broken chains, flops on a falling or
// inverted clock, or a clock that is not an input.
StilSummary write_stil_patterns(std::ostream& out, const Netlist& nl, const TraceResult& chains,
                                const std::vector<TestCube>& patterns, const StilConfig& cfg);

}  // namespace rith
