// SPDX-License-Identifier: Apache-2.0
// `rith run`: the whole flow in one command. Test points, then scan, then
// ATPG with STIL patterns, each a named step in a registry so a research
// method can replace or extend one later (`--steps mytpi,scan,atpg`).
#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <sstream>

#include "internal.hpp"
#include "rith/io.hpp"
#include "rith/tpi.hpp"

namespace rith::cli {

namespace {
std::vector<FlowStep>& step_registry() {
  static std::vector<FlowStep> r;
  return r;
}
void refresh_run_command();
}  // namespace

void register_flow_step(FlowStep step) {
  auto& r = step_registry();
  bool replaced = false;
  for (auto& x : r)
    if (x.name == step.name) x = step, replaced = true;
  if (!replaced) r.push_back(std::move(step));
  refresh_run_command();
}

const std::vector<FlowStep>& flow_steps() {
  commands();  // make sure the built-in steps are registered
  return step_registry();
}

std::string default_flow() { return "tpi,scan,atpg"; }

std::string FlowState::path(const std::string& suffix) const {
  return (std::filesystem::path(out_dir) / (base + suffix)).string();
}

namespace detail {
int cmd_run(Session& s, const Args& a);
namespace {

std::vector<std::string> split_commas(const std::string& s) {
  std::vector<std::string> v;
  std::string cur;
  for (const char c : s + ",") {
    if (c == ',') {
      if (!cur.empty()) v.push_back(cur);
      cur.clear();
    } else if (c != ' ') {
      cur += c;
    }
  }
  return v;
}

}  // namespace

// ---- tpi step ----
void step_tpi(Session& s, FlowState& st) {
  const Args& a = *st.args;
  Json& j = st.steps["tpi"];
  TpiConfig cfg;
  cfg.max_points = a.count("--points", 16);
  if (cfg.max_points == 0) {
    s.print("skipped (--points 0)\n");
    j["skipped"] = "--points 0";
    return;
  }
  if (a.has("--observe-only") && a.has("--control-only"))
    throw UsageError("--observe-only and --control-only cannot be used together");
  cfg.patterns = a.has("--tp-patterns") ? a.count("--tp-patterns", 32768) : a.count("--patterns", 32768);
  cfg.observe = !a.has("--control-only");
  cfg.control = !a.has("--observe-only");
  cfg.seed = a.count("--seed", 1);
  if (a.has("--cop-only")) cfg.refine_every = 0;
  const std::string enable = a.text("--enable", "tp_en");
  const TpiChoice method = tpi_choice(a, !st.params_checked);
  const std::string what = method.builtin() ? "tpi " : "tpi " + method.method->name + " ";

  if (st.design_mode) {
    const auto before = elaborate(st.design, s.library(), st.input);
    const Netlist& nl = before.netlist;
    cfg.allowed.assign(nl.size(), 0);  // real nets only, not inside cells
    for (GateId g = 0; g < nl.size(); ++g) cfg.allowed[g] = st.design.find_net(nl.gate(g).name) != kNoNet;
    const auto r = tpi_select(s, nl, cfg, enable, j, method);
    if (r.points.empty()) {
      s.print("no test point helps; the netlist is unchanged\n");
      return;
    }
    const std::string out = st.path("_tp.v");
    const bool ok = tpi_insert_design(s, st.design, nl, r, enable, a.text("--clock"), before, out, j);
    if (st.write_files) {
      write_verilog_design_file(out, st.design);
      s.wrote(out);
      j["netlist"] = out;
    }
    st.tp_enable = enable;
    st.tp_points += r.points.size();
    st.history.push_back(what + std::to_string(r.points.size()) + " points");
    st.atpg.reset();  // the design changed
    if (!ok) st.failed = true;
    return;
  }
  const auto r = tpi_select(s, st.netlist, cfg, enable, j, method);
  if (r.points.empty()) {
    s.print("no test point helps; the netlist is unchanged\n");
    return;
  }
  st.netlist = apply_test_points(st.netlist, r.points, enable);
  if (st.write_files) {
    const std::string out = st.path(is_verilog(st.input) ? "_tp.v" : "_tp.bench");
    write_netlist_file(out, st.netlist);
    s.wrote(out);
    j["netlist"] = out;
  }
  st.tp_enable = enable;
  st.tp_points += r.points.size();
  st.history.push_back(what + std::to_string(r.points.size()) + " points");
  st.atpg.reset();
}

// ---- scan step ----
void step_scan(Session& s, FlowState& st) {
  const Args& a = *st.args;
  Json& j = st.steps["scan"];
  if (!st.design_mode) {
    const char* why = "scan insertion needs a Verilog netlist and --lib; ATPG uses the full-scan view instead";
    s.print("skipped: %s\n", why);
    j["skipped"] = why;
    return;
  }
  ScanConfig cfg;
  cfg.chains = a.count("--chains", 0);
  cfg.max_length = a.count("--max-length", 0);
  cfg.se_port = a.text("--se", cfg.se_port);
  cfg.si_prefix = a.text("--si-prefix", cfg.si_prefix);
  cfg.so_prefix = a.text("--so-prefix", cfg.so_prefix);
  const auto before = elaborate(st.design, s.library(), st.input);
  const std::string out = st.path("_scan.v");
  auto run = scan_design(s, st.design, cfg, !a.has("--no-verify"), before, out, j);
  if (st.write_files) {
    write_verilog_design_file(out, st.design);
    s.wrote(out);
    j["netlist"] = out;
    write_scan_files(s, st.design, run.r,
                     {st.path("_scan.def"), st.path("_scan.spf"), st.path("_tessent"), st.path("_scan.rpt"),
                      def_order_option(a)},
                     j);
  }
  st.history.push_back("scan " + std::to_string(run.r.chains.size()) + " chains");
  st.atpg.reset();
  st.scan = std::move(run.r);
  if (!run.ok) st.failed = true;
}

// ---- atpg step ----
void step_atpg(Session& s, FlowState& st) {
  const Args& a = *st.args;
  Json& j = st.steps["atpg"];
  Loaded l;
  if (st.design_mode) l = from_elaboration(st.design, elaborate(st.design, s.library(), st.input));
  else l.nl = st.netlist;

  AtpgRequest req;
  AtpgConfig& cfg = req.cfg;
  cfg.backtrack_limit = a.count("--backtracks", cfg.backtrack_limit);
  cfg.random_patterns = a.count("--random", cfg.random_patterns);
  cfg.seed = a.count("--seed", 1);
  cfg.compact = !a.has("--no-compact");
  cfg.merge_tries = a.count("--merge", cfg.merge_tries);
  cfg.merge_backtracks = a.count("--merge-backtracks", cfg.merge_backtracks);
  cfg.learning = !a.has("--plain");
  cfg.sat_conflicts = a.count("--sat-conflicts", cfg.sat_conflicts);
  if (a.has("--no-sat")) cfg.sat_conflicts = 0;
  cfg.hold = held_inputs(s, a, l.nl);
  req.show_aborted = a.count("--show-aborted", 0);
  req.show_chain_left = a.has("--show-chain-left");
  req.pin_faults = pin_faults_option(a);
  atpg_plugin_options(a, req, !st.params_checked);
  if (st.write_files) req.patterns_file = st.path(".pat");
  req.chains.tie = cfg.hold;
  req.chains.polarity = a.text("--se-active", "auto");
  req.chains.se = st.scan ? st.scan->se_port : a.text("--se");

  // STIL when the netlist has chains (from the scan step, or already there).
  std::string why_not;
  if (l.nl.flops().empty()) {
    why_not = "the netlist has no flops";
  } else {
    try {
      TraceConfig tc;
      const auto tr = find_chains(l.nl, req.chains, tc);
      if (tr.chains.empty()) why_not = "no scan chains found from scan enable " + tc.se_port;
    } catch (const UsageError&) {
      throw;
    } catch (const std::exception& e) {
      why_not = e.what();
    }
  }
  if (why_not.empty()) {
    if (st.write_files) req.stil_file = st.path(".stil"), req.testbench_file = st.path("_tb.v");
    else req.through_chains = true;
  } else if (!l.nl.flops().empty()) {
    s.warn((st.write_files ? "no STIL patterns: " : "testing in the full-scan view, not through chains: ") + why_not);
  }

  auto state = std::make_shared<AtpgState>();
  state->run = atpg_run(s, l, req, j);
  if (!why_not.empty()) j["stil_skipped"] = why_not;
  if (!state->run.ok) st.failed = true;
  state->tested = std::move(l);
  std::string label = st.base;
  for (const auto& h : st.history) label += " > " + h;
  if (const auto m = atpg_method_label(req); !m.empty()) label += " > atpg " + m;
  state->label = label;
  st.atpg = std::move(state);
}

namespace {

// ---- the run command ----
std::string pct(const Json* v) {
  if (!v) return "?";
  char b[32];
  std::snprintf(b, sizeof b, "%.2f%%", v->as_number());
  return b;
}

void summary(Session& s, const FlowState& st) {
  s.print("\nsummary\n");
  for (const auto& [name, j] : st.steps.items()) {
    std::string line;
    if (const auto* sk = j.find("skipped")) {
      line = "skipped: " + sk->as_string();
    } else if (name == "tpi") {
      const auto* p = j.find("points");
      line = std::to_string(p ? p->size() : 0) + " test points, random-pattern coverage " +
             pct(j.find("coverage_before_pct")) + " -> " + pct(j.find("coverage_after_pct"));
      if (const auto* m = j.find("mission_mode_ok")) line += m->as_bool() ? ", mission mode unchanged" : ", MISSION MODE CHANGED";
    } else if (name == "scan") {
      const auto* c = j.find("chains");
      const auto* lg = j.find("longest");
      line = std::to_string(c ? c->size() : 0) + " chains, longest " + std::to_string(lg ? lg->as_int() : 0);
      if (const auto* m = j.find("mission_mode_ok")) line += m->as_bool() ? ", mission mode unchanged" : ", MISSION MODE CHANGED";
      if (const auto* sh = j.find("shift_ok")) line += sh->as_bool() ? ", shift ok" : ", SHIFT FAILED";
    } else if (name == "atpg") {
      const auto* np = j.find("patterns");
      line = pct(j.find("coverage_pct")) + " fault coverage";
      if (const auto* st2 = j.find("stil"))
        line += " (" + pct(st2->find("coverage_with_chain_test_pct")) + " with the chain test)";
      line += ", " + std::to_string(np ? np->as_int() : 0) + " patterns";
      const auto* ab = j.find("aborted");
      line += ", " + std::to_string(ab ? ab->as_int() : 0) + " aborted";
    } else {
      line = "done";
    }
    s.print("  %-6s %s\n", name.c_str(), line.c_str());
  }
}

// --tie names must be inputs of the netlist, or ports the flow adds itself
// (test point enable, scan enable), so a typo fails before any step runs.
void check_ties(const Args& a, const Netlist& nl) {
  std::vector<std::string> inputs;
  for (const GateId g : nl.inputs()) inputs.push_back(nl.gate(g).name);
  inputs.push_back(a.text("--enable", "tp_en"));
  inputs.push_back(a.text("--se", "test_se"));
  for (const auto& [name, value] : a.ties()) {
    if (std::find(inputs.begin(), inputs.end(), name) != inputs.end()) continue;
    const auto near = suggest(name, inputs);
    throw UsageError("--tie " + name + ": " + nl.name + " has no input named '" + name + "'" +
                     (near.empty() ? "" : " (did you mean " + near + "?)"));
  }
}

}  // namespace

int cmd_run(Session& s, const Args& a) {
  FlowState st;
  st.args = &a;
  st.input = a.pos[0];
  st.design_mode = s.library() && is_verilog(st.input);
  const auto steps = split_commas(a.text("--steps", default_flow()));
  if (steps.empty()) throw UsageError("--steps is empty");
  std::vector<const FlowStep*> chosen;
  for (const auto& n : steps) {
    const FlowStep* f = nullptr;
    for (const auto& x : flow_steps())
      if (x.name == n) f = &x;
    if (!f) {
      std::string all;
      for (const auto& x : flow_steps()) all += (all.empty() ? "" : ", ") + x.name;
      throw UsageError("unknown flow step '" + n + "' (steps: " + all + ")");
    }
    chosen.push_back(f);
  }
  {
    // -param applies to every method the flow uses; check them all together.
    std::vector<std::pair<std::string, const std::vector<plugin::Param>*>> used;
    bool tpi = false;
    for (const auto* f : chosen) tpi = tpi || f->name == "tpi";
    TpiChoice tc;
    if (tpi) {
      tc = tpi_choice(a, false);
      used.emplace_back("tpi method " + tc.method->name, &tc.method->params);
    }
    AtpgRequest probe;
    atpg_plugin_options(a, probe, false);
    if (probe.heuristic) used.emplace_back("atpg heuristic " + probe.heuristic->name, &probe.heuristic->params);
    if (probe.fault_list) used.emplace_back("fault list " + probe.fault_list->name, &probe.fault_list->params);
    check_params(plugin_params(a), used);
    st.params_checked = true;
  }
  const std::filesystem::path in(st.input);
  st.base = in.stem().string();
  st.out_dir = a.text("-o", st.base + "_rith");
  std::filesystem::create_directories(st.out_dir);

  if (st.design_mode) {
    st.design = read_verilog_design_file(st.input);
    const auto el = elaborate(st.design, s.library(), st.input);
    for (const auto& w : el.netlist.warnings) s.warn(st.input + ": " + w);
    check_ties(a, el.netlist);
  } else {
    st.netlist = load_netlist(s, st.input);
    if (is_verilog(st.input))
      s.warn("no --lib given: reading " + st.input + " as plain gates; scan insertion and STIL are skipped");
    check_ties(a, st.netlist);
  }

  std::string list;
  for (const auto* f : chosen) list += (list.empty() ? "" : ", ") + f->name;
  s.print("rith run: %s on %s, files in %s\n", list.c_str(), st.input.c_str(), st.out_dir.c_str());
  Json& r = s.result();
  r["input"] = st.input;
  r["output_dir"] = st.out_dir;
  r["mode"] = st.design_mode ? "design (library cells)" : "netlist (basic gates)";
  Json& js = r["steps_run"] = Json::array();
  for (const auto* f : chosen) js.push_back(f->name);

  std::string failed_at;
  for (const auto* f : chosen) {
    s.print("\n== %s ==\n", f->name.c_str());
    st.steps[f->name] = Json::object();
    try {
      f->run(s, st);
    } catch (const UsageError&) {
      throw;
    } catch (const std::exception& e) {
      // Keep what the earlier steps did: report the error and still write the report.
      s.err() << "error: " << e.what() << "\n";
      st.steps[f->name]["error"] = e.what();
      r["error"] = e.what();
      st.failed = true;
    }
    if (st.failed) {
      failed_at = f->name;
      s.print("\nstopped: the %s step failed; later steps did not run\n", f->name.c_str());
      break;
    }
  }
  summary(s, st);
  r["steps"] = st.steps;
  r["ok"] = failed_at.empty();
  if (!failed_at.empty()) r["failed_step"] = failed_at;
  const std::string rep = st.path("_report.json");
  Json copy = r;
  write_text_file(s, rep, [&](std::ostream& o) { o << copy.dump() << "\n"; });
  return failed_at.empty() ? 0 : 1;
}

void add_flow_command() {
  static bool done = false;
  if (done) return;
  done = true;
  register_flow_step({"tpi", "test point insertion (greedy, COP + fault sim)",
                      {{"--points", "K", "most test points; 0 skips the step", "16", false, {}},
                       {"--tp-patterns", "N", "random patterns the TPI cost assumes", "32768", false, {}},
                       {"--observe-only", "", "only observe points", "", false, {}},
                       {"--control-only", "", "only control points", "", false, {}},
                       {"--cop-only", "", "pure COP greedy, no fault-sim re-aiming", "", false, {}},
                       {"--enable", "NAME", "test point enable input", "tp_en", false, {}},
                       {"--clock", "PORT", "clock for the new observe flops", "the busiest clock", false, {}},
                       tpi_method_options("--tpi-method")[0], tpi_method_options("--tpi-method")[1]},
                      step_tpi});
  register_flow_step({"scan", "mux-D scan insertion with mission-mode and shift checks",
                      {{"--chains", "N", "total number of chains", "one per clock domain", false, {}},
                       {"--max-length", "L", "or: longest chain allowed", "no limit", false, {}},
                       {"--se", "PORT", "scan enable port", "test_se", false, {}},
                       {"--si-prefix", "NAME", "scan-in port prefix", "test_si", false, {}},
                       {"--so-prefix", "NAME", "scan-out port prefix", "test_so", false, {}},
                       {"--no-verify", "", "skip the scan checks (not recommended)", "", false, {}},
                       {"--def-order", "floating|ordered",
                        "DEF chain lists: floating (Innovus, ICC2) or one ordered list (OpenROAD scan_opt)", "floating",
                        false, {}}},
                      step_scan});
  register_flow_step({"atpg", "stuck-at ATPG, STIL patterns through the chains",
                      [] {
                        auto v = atpg_engine_options();
                        v.push_back({"--se-active", "auto|1|0", "scan enable polarity, when the scan step did not run",
                                     "auto", false, {}});
                        v.push_back({"--show-chain-left", "", "list faults the chain test does not catch", "", false,
                                     {}});
                        return v;
                      }(),
                      step_atpg});
}

}  // namespace detail

namespace {

void refresh_run_command() {
  CommandSpec run;
  run.name = "run";
  run.args = "<netlist>";
  run.summary = "the whole flow: test points, scan, ATPG and STIL patterns";
  std::ostringstream d;
  d << "Runs the steps in order and writes every file into one folder (-o), named after the input:\n"
       "  NAME_tp.v       netlist with test points        NAME_scan.v     scan-inserted netlist\n"
       "  NAME_scan.spf   STIL protocol (TestMAX)         NAME_tessent.*  Tessent dofile and testproc\n"
       "  NAME_scan.def   DEF scan chains                 NAME.stil       STIL test patterns\n"
       "  NAME.pat        rith patterns                   NAME_tb.v       Verilog testbench, same patterns\n"
       "  NAME_report.json  everything, machine-readable\n"
       "A step that fails a check (mission mode changed, a chain does not shift) stops the flow, exit code 1.\n"
       "A .bench netlist (or Verilog without --lib) runs tpi and atpg in the full-scan view; scan is skipped.\n\n"
       "steps:\n";
  for (const auto& f : step_registry()) d << "  " << f.name << std::string(f.name.size() < 8 ? 8 - f.name.size() : 1, ' ') << f.summary << "\n";
  run.details = d.str();
  run.group = "flow";
  run.min_args = run.max_args = 1;
  run.options = {{"-o", "DIR", "folder for every output file", "NAME_rith", false, {"--output"}},
                 {"--steps", "LIST", "comma-separated steps to run, in order", default_flow(), false, {}},
                 {"--seed", "S", "random seed for every step", "1", false, {}}};
  for (const auto& f : step_registry())
    for (const auto& o : f.options) {
      bool dup = false;
      for (const auto& x : run.options) dup = dup || x.name == o.name;
      if (!dup) run.options.push_back(o);
    }
  run.examples = {"rith run s9234.v --lib saed32.lib --chains 4 --tie RSTB=1 -o out/s9234",
                  "rith run s9234.bench --points 8",
                  "rith run design.v --lib cells.lib --steps scan,atpg"};
  run.run = detail::cmd_run;
  register_command(std::move(run));
}

}  // namespace

}  // namespace rith::cli
