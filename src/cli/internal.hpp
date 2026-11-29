// SPDX-License-Identifier: Apache-2.0
// Shared pieces of the commands and the `run` flow (not a public header).
#pragma once

#include <chrono>
#include <fstream>
#include <map>
#include <string>
#include <vector>

#include "rith/atpg.hpp"
#include "rith/chains.hpp"
#include "rith/cli.hpp"
#include "rith/design.hpp"
#include "rith/tpi.hpp"

namespace rith::cli::detail {

bool is_verilog(const std::string& path);
double seconds_since(std::chrono::steady_clock::time_point t0);

// Reads a netlist and reports its reader warnings.
Netlist load_netlist(Session& s, const std::string& path);

// A netlist and, for a mapped Verilog netlist, the instance name of each flop.
struct Loaded {
  Netlist nl;
  std::vector<std::string> inst_of;  // per gate: instance name for flops, else empty
  std::string cell_name(GateId f) const {
    return f < inst_of.size() && !inst_of[f].empty() ? inst_of[f] : nl.gate(f).name;
  }
};
Loaded load_with_cells(Session& s, const std::string& path);
Loaded from_elaboration(const Design& d, Elaboration e);

template <class F>
void write_text_file(Session& s, const std::string& path, F&& f) {
  std::ofstream out(path);
  if (!out) throw std::runtime_error("cannot write '" + path + "'");
  f(out);
  out.close();
  if (!out) throw std::runtime_error("error writing '" + path + "'");
  s.wrote(path);
}

// How to find the scan chains already in a netlist.
struct ChainSearch {
  std::string se;                // empty: try the usual scan-enable names
  std::string polarity = "auto"; // auto, 1/high, 0/low
  std::map<std::string, bool> tie;
};
TraceResult find_chains(const Netlist& nl, const ChainSearch& cs, TraceConfig& cfg);

// tpi: chooses the points, prints them and the before/after fault simulation.
TpiResult tpi_select(Session& s, const Netlist& nl, const TpiConfig& cfg, const std::string& enable, Json& out);
// Inserts chosen points into a mapped design and checks mission mode (enable = 0).
bool tpi_insert_design(Session& s, Design& d, const Netlist& nl, const TpiResult& r, const std::string& enable,
                       const std::string& clock, const Elaboration& before, const std::string& out_name, Json& out);

// scan: inserts the chains, prints the summary and the checks.
struct ScanRun {
  ScanResult r;
  bool ok = true;
};
ScanRun scan_design(Session& s, Design& d, const ScanConfig& cfg, bool verify, const Elaboration& before,
                    const std::string& out_name, Json& out);
struct ScanFiles {
  std::string def, stil, tessent, report;
};
void write_scan_files(Session& s, const Design& d, const ScanResult& r, const ScanFiles& f, Json& out);

// atpg: runs ATPG, prints the summary, writes the pattern files.
struct AtpgRequest {
  AtpgConfig cfg;
  std::string patterns_file;   // rith's own pattern format; empty = none
  std::string stil_file;       // STIL patterns; empty = none
  ChainSearch chains;          // for STIL
  std::size_t show_aborted = 0;
  bool show_chain_left = false;
};
struct AtpgRun {
  AtpgResult r;
  bool ok = true;
};
AtpgRun atpg_run(Session& s, const Loaded& l, const AtpgRequest& req, Json& out);

// Option lists shared by the standalone commands and `rith run`.
std::vector<OptionSpec> atpg_engine_options();
std::vector<OptionSpec> chain_search_options();

}  // namespace rith::cli::detail
