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
#include "rith/netlist.hpp"

namespace rith {

struct StilConfig {
  std::string se_port;              // scan enable input
  bool se_active_high = true;
  std::map<std::string, bool> hold; // inputs held at a value in shift and capture (resets, test mode)
  std::vector<std::string> cell_names;  // optional, per gate id: the name for ScanCells (instance name)
  std::string period = "100ns";
};

struct StilSummary {
  std::size_t patterns = 0, chains = 0, longest = 0, clocks = 0;
  std::size_t tester_cycles = 0;  // shift and capture cycles, test_setup included
};

// Throws std::runtime_error when the netlist cannot be tested through its
// chains as they are: flops on no chain, broken chains, flops on a falling or
// inverted clock, or a clock that is not an input.
StilSummary write_stil_patterns(std::ostream& out, const Netlist& nl, const TraceResult& chains,
                                const std::vector<TestCube>& patterns, const StilConfig& cfg);

}  // namespace rith
