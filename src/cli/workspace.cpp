// SPDX-License-Identifier: Apache-2.0
// The loaded design (shell and scripts): `load` reads it once, `tpi`, `scan`
// and `atpg` with no file work on it in memory, and the session remembers what
// was done so it can be inspected (`faults`, `coverage`, `why`), tried several
// ways (`checkpoint`, `restore`) and compared (`compare`) before `save`.
#include <algorithm>
#include <cstdio>
#include <filesystem>

#include "internal.hpp"
#include "rith/fault.hpp"
#include "rith/io.hpp"
#include "rith/testability.hpp"

namespace rith::cli::detail {

namespace {

FlowState& loaded(Session& s) {
  if (!s.work) throw UsageError("no design loaded: start with 'load <netlist>' (in 'rith shell' or a script)");
  return *s.work;
}

const AtpgState& last_atpg(Session& s) {
  auto& st = loaded(s);
  if (!st.atpg) throw UsageError("no ATPG results for the design as it is now: run 'atpg' first");
  return *st.atpg;
}

std::string state_line(const FlowState& st) {
  std::string l = st.base;
  for (const auto& h : st.history) l += " > " + h;
  return l;
}

// ---- load ----
int cmd_load(Session& s, const Args& a) {
  // Libraries given here stay for the rest of the session.
  for (const auto& p : a.all("--lib")) s.add_session_library(p);
  for (const auto& p : a.all("--sdc")) s.add_session_sdc(p);
  auto st = std::make_unique<FlowState>();
  st->input = a.pos[0];
  st->base = std::filesystem::path(st->input).stem().string();
  st->design_mode = s.library() && is_verilog(st->input);
  st->write_files = false;
  std::size_t gates = 0, flops = 0, inputs = 0;
  if (st->design_mode) {
    st->design = read_verilog_design_file(st->input);
    const auto el = elaborate(st->design, s.library(), st->input);
    for (const auto& w : el.netlist.warnings) s.warn(st->input + ": " + w);
    gates = el.netlist.size(), flops = el.netlist.flops().size(), inputs = el.netlist.inputs().size();
  } else {
    st->netlist = load_netlist(s, st->input);
    gates = st->netlist.size(), flops = st->netlist.flops().size(), inputs = st->netlist.inputs().size();
  }
  s.print("loaded        %s: %zu gates, %zu inputs, %zu flops (%s)\n", st->base.c_str(), gates, inputs, flops,
          st->design_mode ? "library cells: tpi, scan and atpg can edit it" : "basic gates, full-scan view");
  Json& j = s.result();
  j["design"] = st->base;
  j["input"] = st->input;
  j["mode"] = st->design_mode ? "design" : "netlist";
  j["gates"] = gates;
  j["inputs"] = inputs;
  j["flops"] = flops;
  s.work = std::move(st);
  s.checkpoints.clear();
  s.checkpoints.emplace("loaded", *s.work);
  return 0;
}

}  // namespace

// ---- tpi / scan / atpg on the loaded design ----
int run_on_loaded(Session& s, const Args& a, const std::string& step) {
  if (!s.work)
    throw UsageError("'rith " + step + "' needs a netlist, or a design loaded with 'load' (in 'rith shell' or a script)");
  for (const char* file_only : {"-o", "--def", "--def-order", "--stil", "--tessent", "--report"})
    if (a.has(file_only))
      throw UsageError(std::string(file_only) + " is for '" + step + " <netlist>'; on the loaded design use 'save DIR'");
  FlowState& st = *s.work;
  st.args = &a;
  st.steps = Json::object();
  st.failed = false;
  if (step == "tpi") step_tpi(s, st);
  else if (step == "scan") step_scan(s, st);
  else step_atpg(s, st);
  s.result() = st.steps[step];
  if (step == "atpg" && st.atpg) {
    const auto& r = st.atpg->run.r;
    Json run;
    run["n"] = s.runs.size() + 1;
    run["state"] = st.atpg->label;
    run["test_points"] = st.tp_points;
    run["chains"] = st.scan ? st.scan->chains.size() : 0;
    run["coverage_pct"] = 100 * r.coverage();
    if (st.atpg->run.chains) run["coverage_with_chain_test_pct"] = st.atpg->run.coverage_with_chain_test;
    run["patterns"] = r.patterns.size();
    run["aborted"] = r.aborted;
    run["redundant"] = r.redundant;
    if (const auto* t = s.result().find("time_s")) run["time_s"] = t->as_number();
    s.runs.push_back(std::move(run));
  }
  const bool failed = st.failed;
  st.failed = false;
  st.args = nullptr;
  if (failed) s.err() << "error: the " << step << " step failed a check (the design keeps the change; 'restore' to undo)\n";
  return failed ? 1 : 0;
}

namespace {

// ---- status ----
int cmd_status(Session& s, const Args&) {
  const auto& st = loaded(s);
  s.print("design        %s (%s)\n", st.base.c_str(), st.design_mode ? "library cells" : "basic gates");
  s.print("state         %s\n", state_line(st).c_str());
  s.print("test points   %zu\n", st.tp_points);
  if (st.scan) s.print("scan          %zu chains, scan enable %s\n", st.scan->chains.size(), st.scan->se_port.c_str());
  if (st.atpg)
    s.print("atpg          %.2f%% fault coverage, %zu patterns, %zu aborted\n", 100 * st.atpg->run.r.coverage(),
            st.atpg->run.r.patterns.size(), st.atpg->run.r.aborted);
  else
    s.print("atpg          not run on this state\n");
  std::string names;
  for (const auto& [n, c] : s.checkpoints) names += (names.empty() ? "" : ", ") + n;
  s.print("checkpoints   %s\n", names.c_str());
  Json& j = s.result();
  j["design"] = st.base;
  j["state"] = state_line(st);
  j["test_points"] = st.tp_points;
  j["chains"] = st.scan ? st.scan->chains.size() : 0;
  j["atpg_done"] = st.atpg != nullptr;
  return 0;
}

// ---- checkpoint / restore ----
int cmd_checkpoint(Session& s, const Args& a) {
  const auto& st = loaded(s);
  if (a.pos.empty()) {
    Json& j = s.result()["checkpoints"] = Json::array();
    for (const auto& [n, c] : s.checkpoints) {
      s.print("  %-16s %s\n", n.c_str(), state_line(c).c_str());
      j.push_back(n);
    }
    return 0;
  }
  s.checkpoints.insert_or_assign(a.pos[0], st);
  s.print("checkpoint    %s = %s\n", a.pos[0].c_str(), state_line(st).c_str());
  s.result()["checkpoint"] = a.pos[0];
  return 0;
}

int cmd_restore(Session& s, const Args& a) {
  loaded(s);
  const auto it = s.checkpoints.find(a.pos[0]);
  if (it == s.checkpoints.end()) {
    std::vector<std::string> names;
    for (const auto& [n, c] : s.checkpoints) names.push_back(n);
    const auto near = suggest(a.pos[0], names);
    throw UsageError("no checkpoint named '" + a.pos[0] + "'" + (near.empty() ? "" : " (did you mean " + near + "?)"));
  }
  *s.work = it->second;
  s.print("restored      %s = %s\n", a.pos[0].c_str(), state_line(*s.work).c_str());
  s.result()["restored"] = a.pos[0];
  return 0;
}

// ---- faults / coverage ----
int cmd_faults(Session& s, const Args& a) {
  const auto& at = last_atpg(s);
  const auto& r = at.run.r;
  const Netlist& nl = at.tested.nl;
  std::size_t n[4] = {0, 0, 0, 0};  // detected, redundant, aborted, other
  for (const auto o : r.status) {
    if (o == AtpgOutcome::Detected) ++n[0];
    else if (o == AtpgOutcome::Redundant) ++n[1];
    else if (o == AtpgOutcome::Aborted) ++n[2];
    else ++n[3];
  }
  Json& j = s.result();
  j["detected"] = n[0];
  j["redundant"] = n[1];
  j["aborted"] = n[2];
  if (a.pos.empty()) {
    s.print("faults        %zu collapsed: %zu detected, %zu redundant, %zu aborted\n", r.faults, n[0], n[1], n[2]);
    s.print("              list a class with 'faults aborted', 'faults redundant' or 'faults detected'\n");
    return 0;
  }
  const std::string cls = a.pos[0];
  AtpgOutcome want;
  if (cls == "detected") want = AtpgOutcome::Detected;
  else if (cls == "redundant") want = AtpgOutcome::Redundant;
  else if (cls == "aborted") want = AtpgOutcome::Aborted;
  else throw UsageError("fault class must be detected, redundant or aborted, got '" + cls + "'");
  const std::size_t max = a.count("--max", 20);
  Json& list = j["faults"] = Json::array();
  std::size_t shown = 0, total = 0;
  for (std::size_t i = 0; i < r.faults; ++i)
    if (r.status[i] == want) {
      ++total;
      const auto d = describe(nl, r.fault_list.faults[i]);
      list.push_back(d);
      if (shown < max) s.print("  %s\n", d.c_str()), ++shown;
    }
  if (total > shown) s.print("  ... %zu more (--max N)\n", total - shown);
  if (!total) s.print("no %s faults\n", cls.c_str());
  return 0;
}

int cmd_coverage(Session& s, const Args&) {
  const auto& at = last_atpg(s);
  const auto& r = at.run.r;
  s.print("state         %s\n", at.label.c_str());
  s.print("faults        %zu collapsed, %zu uncollapsed\n", r.faults, r.uncollapsed);
  s.print("coverage      %.2f%% fault coverage, %.2f%% fault efficiency (uncollapsed)\n", 100 * r.coverage(),
          100 * r.efficiency());
  if (at.run.chains) s.print("              %.2f%% with the chain test\n", at.run.coverage_with_chain_test);
  s.print("patterns      %zu, %zu aborted, %zu redundant\n", r.patterns.size(), r.aborted, r.redundant);
  Json& j = s.result();
  j["state"] = at.label;
  j["coverage_pct"] = 100 * r.coverage();
  j["efficiency_pct"] = 100 * r.efficiency();
  if (at.run.chains) j["coverage_with_chain_test_pct"] = at.run.coverage_with_chain_test;
  j["patterns"] = r.patterns.size();
  j["aborted"] = r.aborted;
  return 0;
}

// ---- why ----
int cmd_why(Session& s, const Args& a) {
  auto& st = loaded(s);
  Netlist nl;
  if (st.atpg) nl = st.atpg->tested.nl;
  else if (st.design_mode) nl = elaborate(st.design, s.library(), st.input).netlist;
  else nl = st.netlist;
  const std::string fault = a.pos[0];
  // Where it stands, and how hard its net is by SCOAP (bigger = harder).
  std::string status = "not run";
  if (st.atpg) {
    const auto& r = st.atpg->run.r;
    for (std::size_t i = 0; i < r.faults; ++i)
      if (describe(nl, r.fault_list.faults[i]) == fault) status = std::string(to_string(r.status[i]));
  }
  const std::string net = fault.substr(0, fault.find(' '));
  const GateId g = nl.find(net);
  s.print("fault         %s (last atpg: %s)\n", fault.c_str(), status.c_str());
  Json& j = s.result();
  j["last_atpg"] = status;
  if (g != kNoGate) {
    const auto sc = compute_scoap(nl);
    auto fmt = [](std::uint32_t v) { return v >= kScoapInf ? std::string("inf") : std::to_string(v); };
    s.print("net %-9s CC0 %s, CC1 %s, CO %s (SCOAP: lines to set to control it to 0 / 1, and to observe it)\n",
            net.c_str(), fmt(sc.cc0[g]).c_str(), fmt(sc.cc1[g]).c_str(), fmt(sc.co[g]).c_str());
    j["cc0"] = fmt(sc.cc0[g]);
    j["cc1"] = fmt(sc.cc1[g]);
    j["co"] = fmt(sc.co[g]);
  }
  s.print("PODEM trace:\n");
  return trace_fault(s, nl, fault, a);
}

// ---- compare ----
int cmd_compare(Session& s, const Args&) {
  if (s.runs.empty()) throw UsageError("nothing to compare yet: run 'atpg' on the loaded design (more than once)");
  // The state column is as wide as the longest state (plugin methods make it longer), up to 90.
  int w = 44;
  for (const auto& r : s.runs) w = std::max(w, static_cast<int>(std::min<std::size_t>(90, r.find("state")->as_string().size())));
  s.print("%3s  %-*s %6s %6s %9s %9s %8s %7s %8s\n", "#", w, "state", "points", "chains", "coverage", "+chain",
          "patterns", "aborted", "time");
  Json& j = s.result()["runs"] = Json::array();
  for (const auto& r : s.runs) {
    auto num = [&](const char* k) { const auto* v = r.find(k); return v ? v->as_number() : 0.0; };
    std::string state = r.find("state")->as_string();
    if (state.size() > static_cast<std::size_t>(w)) state = "..." + state.substr(state.size() - static_cast<std::size_t>(w) + 3);
    char chain[16] = "-";
    if (const auto* c = r.find("coverage_with_chain_test_pct")) std::snprintf(chain, sizeof chain, "%.2f%%", c->as_number());
    s.print("%3lld  %-*s %6lld %6lld %8.2f%% %9s %8lld %7lld %7.2fs\n", r.find("n")->as_int(), w, state.c_str(),
            static_cast<long long>(num("test_points")), static_cast<long long>(num("chains")), num("coverage_pct"),
            chain, static_cast<long long>(num("patterns")), static_cast<long long>(num("aborted")), num("time_s"));
    j.push_back(r);
  }
  return 0;
}

// ---- save ----
int cmd_save(Session& s, const Args& a) {
  auto& st = loaded(s);
  const std::string dir = a.pos.empty() ? st.base + "_rith" : a.pos[0];
  std::filesystem::create_directories(dir);
  st.out_dir = dir;
  Json& j = s.result();
  j["dir"] = dir;
  j["state"] = state_line(st);
  if (st.design_mode) {
    const auto out = st.path(".v");
    write_verilog_design_file(out, st.design);
    s.wrote(out);
    if (st.scan)
      write_scan_files(s, st.design, *st.scan,
                       {st.path("_scan.def"), st.path("_scan.spf"), st.path("_tessent"), st.path("_scan.rpt")}, j);
  } else {
    const auto out = st.path(is_verilog(st.input) ? ".v" : ".bench");
    write_netlist_file(out, st.netlist);
    s.wrote(out);
  }
  if (st.atpg) {
    const auto& at = *st.atpg;
    write_text_file(s, st.path(".pat"), [&](std::ostream& o) { write_patterns(o, at.tested.nl, at.run.r.patterns); });
    if (at.run.chains) {
      write_text_file(s, st.path(".stil"), [&](std::ostream& o) {
        write_stil_patterns(o, at.tested.nl, at.run.trace, at.run.r.patterns, at.run.stil);
      });
      TestbenchConfig tb;
      tb.ports = at.tested.ports;
      write_text_file(s, st.path("_tb.v"), [&](std::ostream& o) {
        write_verilog_testbench(o, at.tested.nl, at.run.trace, at.run.r.patterns, at.run.stil, tb);
      });
    }
  }
  if (!s.runs.empty()) {
    Json runs = Json::array();
    for (const auto& r : s.runs) runs.push_back(r);
    write_text_file(s, st.path("_runs.json"), [&](std::ostream& o) { o << runs.dump() << "\n"; });
  }
  return 0;
}

}  // namespace

void add_workspace_commands() {
  const std::string g = "session";
  register_command({"load", "<netlist>", "read a design to work on in memory (shell and scripts)",
                    "After 'load', tpi, scan and atpg without a file work on this design, one after another, "
                    "without writing files. Libraries given with --lib stay for the rest of the session. "
                    "Loading again replaces the design and its checkpoints; the compare table is kept.",
                    g, 1, 1, {}, {"load s5378.v --lib saed32.lib", "load circuits/iscas89/s9234.bench"}, cmd_load});
  register_command({"status", "", "what has been done to the loaded design", "", g, 0, 0, {}, {}, cmd_status});
  register_command({"checkpoint", "[NAME]", "remember the loaded design as it is now (no name: list them)",
                    "'load' makes a checkpoint named 'loaded'. A checkpoint keeps the design, its scan chains and "
                    "its ATPG results.",
                    g, 0, 1, {}, {"checkpoint base"}, cmd_checkpoint});
  register_command({"restore", "<NAME>", "go back to a checkpoint", "", g, 1, 1, {}, {"restore base"}, cmd_restore});
  register_command({"faults", "[detected|redundant|aborted]", "the fault list of the last atpg: counts, or one class",
                    "", g, 0, 1, {{"--max", "N", "list at most N faults", "20", false, {}}},
                    {"faults", "faults aborted --max 50"}, cmd_faults});
  register_command({"coverage", "", "coverage of the last atpg on the loaded design", "", g, 0, 0, {}, {},
                    cmd_coverage});
  register_command({"why", "<FAULT>", "explain one fault: its status, SCOAP, and the PODEM trace",
                    "Name the fault as rith prints it, in quotes: \"n437 SA0\" or \"3 -> 10.in1 SA1\".", g, 1, 1,
                    {{"--backtracks", "N", "PODEM effort for the trace", "1000", false, {}},
                     {"--plain", "", "plain PODEM, without learning", "", false, {}}},
                    {"why \"n437 SA0\""}, cmd_why});
  register_command({"compare", "", "table of every atpg run in this session",
                    "Each atpg on the loaded design adds a row: the steps that made that state, test points, "
                    "chains, coverage (and with the chain test), patterns, aborted faults and time.",
                    g, 0, 0, {}, {}, cmd_compare});
  register_command({"save", "[DIR]", "write the loaded design and its results to a folder",
                    "Writes NAME.v (or .bench), the scan files (SPF, DEF, Tessent, report) if it has chains, "
                    "NAME.pat, NAME.stil and NAME_tb.v (Verilog testbench) from the last atpg, and NAME_runs.json with the compare table.",
                    g, 0, 1, {}, {"save out/s5378"}, cmd_save});
}

}  // namespace rith::cli::detail
