// SPDX-License-Identifier: Apache-2.0
// SDC (Synopsys Design Constraints) input: the parts a DFT tool needs.
//
//   create_clock        which input ports are clocks (name, period, waveform)
//   set_case_analysis   inputs held at a constant in every pattern, like --tie
//   set_logic_zero/one  the same, as Design Compiler spells it
//
// The file is read with a small Tcl subset: comments, backslash line
// continuation, braces, quotes, `set` variables and [command] substitution for
// the object queries (get_ports, get_pins, get_clocks, all_inputs, ...). This
// is what Design Compiler's write_sdc, Genus and OpenSTA produce. Timing-only
// commands (delays, loads, exceptions) are counted and skipped; any other
// command is skipped with a warning.
#pragma once

#include <iosfwd>
#include <map>
#include <string>
#include <vector>

#include "rith/netlist.hpp"

namespace rith {

struct SdcClock {
  std::string name;                  // -name, else the first source
  std::vector<std::string> sources;  // port name patterns as written; empty = virtual clock
  bool on_pins = false;              // the sources were pins or nets (get_pins, get_nets)
  double period = 0;                 // in the file's time unit
  std::vector<double> waveform;      // edge times; empty means {0, period/2}
  std::string file;
  int line = 0;
};

struct SdcCase {
  std::string object;  // port name pattern as written
  bool pin = false;    // a pin or net, not a port: rith only holds ports
  bool value = false;
  std::string file;
  int line = 0;
};

struct Sdc {
  std::vector<std::string> files;
  std::vector<SdcClock> clocks;
  std::vector<SdcCase> cases;               // in file order; a later one wins
  std::map<std::string, std::size_t> timing_only;  // skipped timing commands and how often
  std::map<std::string, std::size_t> unknown;      // other skipped commands
  std::vector<std::string> warnings;        // "file:line: ..."
  std::string time_unit;                    // set_units -time, if given
  bool empty() const { return files.empty(); }
};

// Throws std::runtime_error with "file:line:" on syntax errors (unbalanced
// braces, brackets or quotes).
Sdc read_sdc(std::istream& in, const std::string& filename = "<sdc>");
Sdc read_sdc_file(const std::string& path);
// Appends `from` to `into` (several --sdc files act as one, in order).
void merge_into(Sdc& into, const Sdc& from);

// True if an SDC name pattern (* and ? wildcards) names `name`. A pattern
// without an index also names every bit of a bus: "data" names "data[3]".
bool sdc_match(const std::string& pattern, const std::string& name);

// The SDC applied to a netlist's input ports.
struct SdcBinding {
  std::map<std::string, bool> hold;          // input -> value (set_case_analysis)
  std::map<std::string, std::string> clocks; // input -> clock name (create_clock)
  std::vector<std::string> warnings;         // objects that name no input, conflicts, pins
};
SdcBinding bind_sdc(const Sdc& sdc, const Netlist& nl);

// Compares the SDC clocks with the clocks the flops really use (traced back
// through buffers and inverters to an input). Warnings for flops clocked by
// an input the SDC does not declare, and for SDC clocks that clock no flop.
std::vector<std::string> check_sdc_clocks(const SdcBinding& b, const Netlist& nl);

}  // namespace rith
