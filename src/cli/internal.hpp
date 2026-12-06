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
#include "rith/plugin.hpp"
#include "rith/stil.hpp"
#include "rith/testbench.hpp"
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
  std::vector<CellPin> cell_pins;    // library cell pins and ports (empty: not a library netlist)
  std::vector<TestbenchPort> ports;  // the Verilog module's ports as declared (empty: scalar ports, as nl names them)
  std::string cell_name(GateId f) const {
    return f < inst_of.size() && !inst_of[f].empty() ? inst_of[f] : nl.gate(f).name;
  }
};
Loaded load_with_cells(Session& s, const std::string& path);
Loaded from_elaboration(const Design& d, Elaboration e);
std::vector<TestbenchPort> testbench_ports(const Design& d);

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

// ---- SDC (--sdc, read_sdc) ----
// Inputs held at a value: the SDC's set_case_analysis, then --tie on top (a
// --tie wins). Prints a one-line SDC summary and its warnings once per command.
std::map<std::string, bool> held_inputs(Session& s, const Args& a, const Netlist& nl);
// Warns (once per command) where the SDC clocks and the flops' clocks differ.
void check_clocks(Session& s, const Netlist& nl);

// ---- plugins (plugin.cpp) ----
// -param NAME=VALUE options.
plugin::Params plugin_params(const Args& a);
// UsageError for a -param no chosen method declares.
void check_params(const plugin::Params& p,
                  const std::vector<std::pair<std::string, const std::vector<plugin::Param>*>>& methods);
// What a method gets: params, seed, text output through the session, its report.
plugin::Context plugin_context(Session& s, std::uint64_t seed, plugin::Params p, Json& report);

// The TPI method a command uses: -method (tpi) or --tpi-method (run), default greedy.
struct TpiChoice {
  const plugin::TpiMethod* method = nullptr;
  plugin::Params params;
  bool builtin() const;
};
TpiChoice tpi_choice(const Args& a, bool check_params_now = true);

// tpi: chooses the points, prints them and the before/after fault simulation.
TpiResult tpi_select(Session& s, const Netlist& nl, TpiConfig cfg, const std::string& enable, Json& out,
                     const TpiChoice& method);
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
  DefOrder def_order = DefOrder::Floating;
};
// --def-order floating|ordered
DefOrder def_order_option(const Args& a);
void write_scan_files(Session& s, const Design& d, const ScanResult& r, const ScanFiles& f, Json& out);

// atpg: runs ATPG, prints the summary, writes the pattern files.
struct AtpgRequest {
  AtpgConfig cfg;
  std::string patterns_file;   // rith's own pattern format; empty = none
  std::string stil_file;       // STIL patterns; empty = none
  std::string testbench_file;  // Verilog testbench for the same patterns; empty = none
  ChainSearch chains;          // for STIL
  bool through_chains = false; // test through the scan chains (scan enable off, chain test) without a STIL file
  std::size_t show_aborted = 0;
  bool show_chain_left = false;
  bool pin_faults = false;     // --faults pins: faults on cell pins and ports, with TetraMAX-style classes
  const plugin::AtpgHeuristic* heuristic = nullptr;  // -heuristic NAME
  const plugin::FaultListMethod* fault_list = nullptr;  // -faults NAME (a plugin's)
  plugin::Params params;      // -param NAME=VALUE for both
};
// -heuristic, -faults NAME and -param into the request; UsageError for unknown names.
void atpg_plugin_options(const Args& a, AtpgRequest& req, bool check_params_now = true);
// "heuristic X, faults Y" for the run's label; empty when neither is used.
std::string atpg_method_label(const AtpgRequest& req);
// --faults nets|pins|NAME (nets is the default); true for pins.
bool pin_faults_option(const Args& a);
struct AtpgRun {
  AtpgResult r;
  bool ok = true;
  bool chains = false;          // tested through traced scan chains
  TraceResult trace;            // the chains, when `chains`
  StilConfig stil;              // how to write the STIL, when `chains`
  double coverage_with_chain_test = 0;  // percent, when `chains`
  bool has_classes = false;
  FaultClasses classes;         // TetraMAX-style classes, with --faults pins
};
AtpgRun atpg_run(Session& s, const Loaded& l, const AtpgRequest& req, Json& out);

}  // namespace rith::cli::detail

namespace rith::cli {
// The last ATPG run on a FlowState: the netlist it ran on and its result.
struct AtpgState {
  detail::Loaded tested;
  detail::AtpgRun run;
  std::string label;  // the design's history when it ran
};
}  // namespace rith::cli

namespace rith::cli::detail {

// The flow steps (also run by tpi / scan / atpg on a loaded design).
void step_tpi(Session& s, FlowState& st);
void step_scan(Session& s, FlowState& st);
void step_atpg(Session& s, FlowState& st);

// tpi / scan / atpg with no file: the step on the design loaded with `load`.
int run_on_loaded(Session& s, const Args& a, const std::string& step);

// PODEM on one fault, every step printed (atpg --trace, why).
int trace_fault(Session& s, const Netlist& nl, const std::string& fault, const Args& a);

// Option lists shared by the standalone commands and `rith run`.
std::vector<OptionSpec> atpg_engine_options();
std::vector<OptionSpec> chain_search_options();
std::vector<OptionSpec> tpi_method_options(const std::string& method_option);

}  // namespace rith::cli::detail
