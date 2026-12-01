// SPDX-License-Identifier: Apache-2.0
// A Verilog testbench for the scan patterns: an independent sign-off check of
// the STIL file in any Verilog simulator (Icarus, VCS, Xcelium, Questa), on the
// scan-inserted netlist with the library's own cell models.
//
// The testbench applies exactly the cycles of the STIL file written for the
// same patterns (scan_program() in stil.hpp is the one source of both):
//
//   test_setup     clocks off, scan enable off, held inputs (resets off) at their values
//   chain test     0011... and then its inverse shifted through every chain and
//                  compared at scan-out: a broken chain shows here, with the
//                  chain and the cell that fails
//   reset test     (asynchronous resets) load the opposite of the reset values,
//                  turn the resets on with no clock, unload the reset values
//   patterns       load, force inputs and measure outputs, pulse the clocks, and
//                  compare the captured values on the next unload
//
// Each tester cycle has the STIL timing: inputs change at 0 ns, outputs are
// strobed at 40 ns, the clocks pulse from 45 to 55 ns, the period is 100 ns.
// Every mismatch is printed with the step, the port or chain cell, the expected
// and the simulated value; the run ends with "PASS" or "FAIL". Plusargs:
//   +chain_only     stop after the chain test
//   +max_errors=N   print at most N mismatches (default 20; all are counted)
//   +vcd            dump waveforms to <testbench module>.vcd
#pragma once

#include <iosfwd>
#include <string>
#include <vector>

#include "rith/stil.hpp"

namespace rith {

// A port of the netlist's module as declared, so that buses connect as buses.
struct TestbenchPort {
  std::string name;
  bool input = true;
  bool vector = false;  // [msb:lsb]
  long msb = 0, lsb = 0;
};

struct TestbenchConfig {
  std::string module;     // the netlist's module; empty: the netlist's name
  std::string tb_module;  // empty: <module>_rith_tb
  // The module's ports as declared. Empty: one scalar port per netlist input
  // and output, named as the netlist names them (as write_verilog writes it).
  std::vector<TestbenchPort> ports;
};

// Throws std::runtime_error as write_stil_patterns does.
StilSummary write_verilog_testbench(std::ostream& out, const Netlist& nl, const TraceResult& chains,
                                    const std::vector<TestCube>& patterns, const StilConfig& cfg,
                                    const TestbenchConfig& tb = {});

}  // namespace rith
