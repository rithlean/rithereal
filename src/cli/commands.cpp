// SPDX-License-Identifier: Apache-2.0
// The built-in rith commands. Each one loads its files, calls the library and
// prints a summary; the same numbers go into the JSON report.
#include <algorithm>
#include <cstdio>

#include "internal.hpp"
#include "rith/fault.hpp"
#include "rith/io.hpp"
#include "rith/sim.hpp"
#include "rith/stil.hpp"
#include "rith/testability.hpp"

namespace rith::cli::detail {

bool is_verilog(const std::string& path) {
  auto ends = [&](const char* s) {
    const std::string x(s);
    return path.size() >= x.size() && path.compare(path.size() - x.size(), x.size(), x) == 0;
  };
  return ends(".v") || ends(".vg") || ends(".sv");
}

double seconds_since(std::chrono::steady_clock::time_point t0) {
  return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
}

Netlist load_netlist(Session& s, const std::string& path) {
  auto nl = read_netlist_file(path, s.library());
  for (const auto& w : nl.warnings) s.warn(path + ": " + w);
  return nl;
}

std::vector<TestbenchPort> testbench_ports(const Design& d) {
  std::vector<TestbenchPort> r;
  for (const auto& p : d.ports) {
    TestbenchPort t;
    t.name = p.name;
    t.input = p.dir == PortDir::Input;
    if (p.range) t.vector = true, t.msb = p.range->msb, t.lsb = p.range->lsb;
    r.push_back(t);
  }
  return r;
}

Loaded from_elaboration(const Design& d, Elaboration e) {
  Loaded l;
  l.nl = std::move(e.netlist);
  l.inst_of.resize(l.nl.size());
  for (std::size_t i = 0; i < e.flop_of_instance.size(); ++i)
    if (e.flop_of_instance[i] != kNoGate) l.inst_of[e.flop_of_instance[i]] = d.instances[i].name;
  l.cell_pins = std::move(e.cell_pins);
  l.ports = testbench_ports(d);
  return l;
}

Loaded load_with_cells(Session& s, const std::string& in) {
  if (s.library() && is_verilog(in)) {
    const auto d = read_verilog_design_file(in);
    Loaded l = from_elaboration(d, elaborate(d, s.library(), in));
    for (const auto& w : l.nl.warnings) s.warn(in + ": " + w);
    return l;
  }
  Loaded l;
  l.nl = load_netlist(s, in);
  // The module's ports as declared, so a testbench connects buses as buses.
  if (is_verilog(in)) l.ports = testbench_ports(read_verilog_design_file(in));
  return l;
}

TraceResult find_chains(const Netlist& nl, const ChainSearch& cs, TraceConfig& cfg) {
  cfg.tie = cs.tie;
  std::string se = cs.se;
  if (se.empty())
    for (const char* c : {"SE", "test_se", "scan_en", "scan_enable", "TE", "se"})
      if (nl.find(c) != kNoGate && nl.gate(nl.find(c)).type == GateType::Input) {
        se = c;
        break;
      }
  if (se.empty()) throw std::runtime_error("no scan enable input found; name it with --se");
  cfg.se_port = se;
  TraceResult r;
  if (cs.polarity == "auto") {  // active high, else active low
    r = trace_scan_chains(nl, cfg);
    if (r.chains.empty()) {
      cfg.se_active_high = false;
      auto low = trace_scan_chains(nl, cfg);
      if (!low.chains.empty()) r = std::move(low);
      else cfg.se_active_high = true;
    }
  } else {
    if (cs.polarity != "0" && cs.polarity != "1" && cs.polarity != "low" && cs.polarity != "high")
      throw UsageError("--se-active expects auto, 1 (high) or 0 (low), got '" + cs.polarity + "'");
    cfg.se_active_high = cs.polarity != "0" && cs.polarity != "low";
    r = trace_scan_chains(nl, cfg);
  }
  return r;
}

namespace {
std::string count_list(const std::map<std::string, std::size_t>& m) {
  std::size_t n = 0;
  for (const auto& [c, k] : m) n += k;
  return std::to_string(n);
}
}  // namespace

std::map<std::string, bool> held_inputs(Session& s, const Args& a, const Netlist& nl) {
  std::map<std::string, bool> hold;
  if (const Sdc* sdc = s.sdc()) {
    const SdcBinding b = bind_sdc(*sdc, nl);
    hold = b.hold;
    if (s.first_time("sdc summary")) {
      std::string files;
      for (const auto& f : sdc->files) files += (files.empty() ? "" : ", ") + f;
      std::size_t virt = 0;
      for (const auto& c : sdc->clocks) virt += c.sources.empty();
      s.print("sdc           %s: %zu clock(s) on %zu input(s)%s, %zu input(s) held by set_case_analysis, "
              "%s timing-only command(s) skipped\n",
              files.c_str(), sdc->clocks.size(), b.clocks.size(),
              virt ? (" (" + std::to_string(virt) + " virtual)").c_str() : "", b.hold.size(),
              count_list(sdc->timing_only).c_str());
      for (const auto& w : sdc->warnings) s.warn(w);
      for (const auto& w : b.warnings) s.warn(w);
      Json& j = s.result()["sdc"];
      Json& jf = j["files"] = Json::array();
      for (const auto& f : sdc->files) jf.push_back(f);
      Json& jc = j["clocks"] = Json::array();
      for (const auto& c : sdc->clocks) {
        Json x;
        x["name"] = c.name;
        Json& src = x["sources"] = Json::array();
        for (const auto& p : c.sources) src.push_back(p);
        x["period"] = c.period;
        Json& wf = x["waveform"] = Json::array();
        for (const double e : c.waveform) wf.push_back(e);
        jc.push_back(std::move(x));
      }
      Json& jh = j["held"] = Json::object();
      for (const auto& [n, v] : b.hold) jh[n] = v ? 1 : 0;
      Json& jt = j["timing_only_skipped"] = Json::object();
      for (const auto& [c, k] : sdc->timing_only) jt[c] = k;
      Json& ju = j["unknown_skipped"] = Json::object();
      for (const auto& [c, k] : sdc->unknown) ju[c] = k;
    }
  }
  for (const auto& [n, v] : a.ties()) {
    if (const auto it = hold.find(n); it != hold.end() && it->second != v && s.first_time("tie over sdc " + n))
      s.warn("--tie " + n + "=" + (v ? "1" : "0") + " replaces the SDC's set_case_analysis " + (it->second ? "1" : "0"));
    hold[n] = v;
  }
  return hold;
}

void check_clocks(Session& s, const Netlist& nl) {
  const Sdc* sdc = s.sdc();
  if (!sdc || sdc->clocks.empty()) return;
  for (const auto& w : check_sdc_clocks(bind_sdc(*sdc, nl), nl))
    if (s.first_time("clock check: " + w)) s.warn(w);
}

std::vector<OptionSpec> chain_search_options() {
  return {
      {"--se", "PORT", "scan enable input", "SE, test_se, scan_en, ... whichever exists", false, {}},
      {"--se-active", "auto|1|0", "scan enable polarity", "auto", false, {}},
  };
}

std::vector<OptionSpec> atpg_engine_options() {
  return {
      {"--backtracks", "N", "PODEM effort per fault; 0 = no limit", "1000", false, {}},
      {"--random", "N", "random patterns tried first (more patterns, sometimes faster)", "0", false, {}},
      {"--seed", "S", "random seed", "1", false, {}},
      {"--no-compact", "", "keep every pattern (no reverse-order compaction)", "", false, {}},
      {"--merge", "N", "dynamic compaction: more faults tried in each test's X bits; 0 = off", "200", false, {}},
      {"--merge-backtracks", "N", "PODEM effort for each of those faults", "20", false, {}},
      {"--plain", "", "plain PODEM, without SOCRATES learning and unique sensitization", "", false, {}},
      {"--sat-conflicts", "N", "SAT effort on the faults PODEM aborts", "10000", false, {}},
      {"--no-sat", "", "skip the SAT fallback", "", false, {}},
      {"--tie", "PORT=0|1", "hold an input at a value in every pattern (reset, test mode)", "", true, {}},
      {"--show-aborted", "N", "list up to N aborted faults", "0", false, {}},
      {"--faults", "nets|pins|NAME", "where faults go: every net, cell pins and ports only (as TetraMAX counts), or a plugin's fault list", "nets", false, {}},
      {"--heuristic", "NAME", "a plugin's ATPG heuristic: fault order and/or starting patterns (see 'rith plugins')", "default", false, {}},
      {"--param", "NAME=VALUE", "a parameter of the chosen method(s); repeatable", "", true, {}},
  };
}

bool pin_faults_option(const Args& a) { return a.text("--faults", "nets") == "pins"; }

namespace {

AtpgConfig atpg_config(const Args& a) {
  AtpgConfig cfg;
  cfg.backtrack_limit = a.count("--backtracks", cfg.backtrack_limit);
  cfg.random_patterns = a.count("--random", cfg.random_patterns);
  cfg.seed = a.count("--seed", 1);
  cfg.compact = !a.has("--no-compact");
  cfg.merge_tries = a.count("--merge", cfg.merge_tries);
  cfg.merge_backtracks = a.count("--merge-backtracks", cfg.merge_backtracks);
  cfg.learning = !a.has("--plain");
  cfg.sat_conflicts = a.count("--sat-conflicts", cfg.sat_conflicts);
  if (a.has("--no-sat")) cfg.sat_conflicts = 0;
  cfg.hold = a.ties();
  return cfg;
}

ChainSearch chain_search(const Args& a) {
  ChainSearch cs;
  cs.se = a.text("--se");
  cs.polarity = a.text("--se-active", "auto");
  cs.tie = a.ties();
  return cs;
}

Json names(const std::vector<std::string>& v) {
  Json j = Json::array();
  for (const auto& x : v) j.push_back(x);
  return j;
}

// ---- stats ----
int cmd_stats(Session& s, const Args& a) {
  const auto nl = load_netlist(s, a.pos[0]);
  s.print("design   %s\n", nl.name.c_str());
  s.print("inputs   %zu\n", nl.inputs().size());
  s.print("outputs  %zu\n", nl.outputs().size());
  s.print("flops    %zu\n", nl.flops().size());
  s.print("gates    %zu\n", nl.size());
  s.print("depth    %zu\n", static_cast<std::size_t>(nl.depth()));
  Json& r = s.result();
  r["design"] = nl.name;
  r["inputs"] = nl.inputs().size();
  r["outputs"] = nl.outputs().size();
  r["flops"] = nl.flops().size();
  r["gates"] = nl.size();
  r["depth"] = static_cast<std::size_t>(nl.depth());
  Json& mix = r["gate_mix"] = Json::object();
  for (auto t : {GateType::Buf, GateType::Not, GateType::And, GateType::Nand, GateType::Or, GateType::Nor,
                 GateType::Xor, GateType::Xnor, GateType::Mux2, GateType::Const0, GateType::Const1}) {
    if (auto c = nl.count(t)) {
      s.print("  %s\t%zu\n", std::string(to_string(t)).c_str(), static_cast<std::size_t>(c));
      mix[std::string(to_string(t))] = static_cast<std::size_t>(c);
    }
  }
  return 0;
}

// ---- convert ----
int cmd_convert(Session& s, const Args& a) {
  if (a.has("--cells")) {  // Verilog -> Verilog through the structural Design, as scan writes it back
    if (!is_verilog(a.pos[0]) || !is_verilog(a.pos[1])) throw UsageError("convert --cells reads and writes Verilog: rith convert in.v out.v --cells");
    const auto d = read_verilog_design_file(a.pos[0]);
    write_verilog_design_file(a.pos[1], d);
    s.print("wrote %s (%zu instances, %zu assigns)\n", a.pos[1].c_str(), d.instances.size(), d.assigns.size());
    s.result()["instances"] = d.instances.size();
    s.result()["output"] = a.pos[1];
    return 0;
  }
  const auto nl = load_netlist(s, a.pos[0]);
  write_netlist_file(a.pos[1], nl);
  s.print("wrote %s (%zu gates)\n", a.pos[1].c_str(), nl.size());
  s.result()["gates"] = nl.size();
  s.result()["output"] = a.pos[1];
  return 0;
}

// ---- equiv ----
int cmd_equiv(Session& s, const Args& a) {
  const auto na = load_netlist(s, a.pos[0]);
  const auto nb = load_netlist(s, a.pos[1]);
  EquivalenceOptions opt;
  if (a.pos.size() > 2) {  // old form: rith equiv a b BLOCKS
    Args tmp;
    tmp.set("blocks", a.pos[2]);
    opt.blocks = tmp.count("blocks", 256);
  } else {
    opt.blocks = a.count("--blocks", 256);
  }
  opt.seed = a.count("--seed", 1);
  opt.tie = a.ties();
  for (const auto& n : a.all("--ignore")) opt.ignore.insert(n);
  const auto r = compare_by_simulation(na, nb, opt);
  Json& j = s.result();
  j["equivalent"] = r.equivalent;
  j["patterns"] = r.patterns;
  if (r.equivalent) {
    s.print("no difference found in %zu random patterns\n", r.patterns);
    return 0;
  }
  j["mismatch"] = r.mismatch;
  s.print("DIFFERENT: %s (after up to %zu patterns)\n", r.mismatch.c_str(), r.patterns);
  return 1;
}

// ---- chains ----
int cmd_chains(Session& s, const Args& a) {
  const Loaded l = load_with_cells(s, a.pos[0]);
  const Netlist& nl = l.nl;
  TraceConfig cfg;
  ChainSearch cs = chain_search(a);
  cs.tie = held_inputs(s, a, nl);
  const auto r = find_chains(nl, cs, cfg);
  std::size_t on = 0, longest = 0;
  for (const auto& c : r.chains) on += c.cells.size(), longest = std::max(longest, c.cells.size());
  s.print("design        %s (%zu flops)\n", nl.name.c_str(), nl.flops().size());
  s.print("scan enable   %s, active %s\n", cfg.se_port.c_str(), cfg.se_active_high ? "high" : "low");
  s.print("chains        %zu, longest %zu, %zu flops on chains, %zu off\n", r.chains.size(), longest, on,
          r.off_chain.size());
  Json& j = s.result();
  j["design"] = nl.name;
  j["flops"] = nl.flops().size();
  j["scan_enable"] = cfg.se_port;
  j["scan_enable_active_high"] = cfg.se_active_high;
  j["longest"] = longest;
  Json& jc = j["chains"] = Json::array();
  const bool cells = a.has("--cells");
  for (std::size_t i = 0; i < r.chains.size(); ++i) {
    const auto& c = r.chains[i];
    s.print("  chain %-5zu %s -> %s, %zu cells%s\n", i + 1, c.si_port.c_str(), c.so_port.c_str(), c.cells.size(),
            c.so_inverted ? ", inverting" : "");
    Json x;
    x["scan_in"] = c.si_port;
    x["scan_out"] = c.so_port;
    x["length"] = c.cells.size();
    x["inverting"] = c.so_inverted;
    Json& xc = x["cells"] = Json::array();
    for (const auto& cell : c.cells) {
      if (cells) s.print("    %s%s\n", l.cell_name(cell.flop).c_str(), cell.inverted ? " (inverted)" : "");
      Json y;
      y["name"] = l.cell_name(cell.flop);
      y["inverted"] = cell.inverted;
      xc.push_back(std::move(y));
    }
    jc.push_back(std::move(x));
  }
  for (const auto& b : r.broken) s.print("  broken      %s: its chain does not reach a scan-in input\n", b.c_str());
  j["broken"] = names(r.broken);
  const std::size_t show = a.count("--show-off", 10);
  Json& off = j["off_chain"] = Json::array();
  for (std::size_t i = 0; i < r.off_chain.size(); ++i) {
    if (i < show) s.print("  off chain   %s\n", l.cell_name(r.off_chain[i]).c_str());
    off.push_back(l.cell_name(r.off_chain[i]));
  }
  if (r.off_chain.size() > show) s.print("  off chain   ... %zu more\n", r.off_chain.size() - show);
  return r.chains.empty() ? 1 : 0;
}

// ---- faultsim ----
int cmd_faultsim(Session& s, const Args& a) {
  const auto nl = load_netlist(s, a.pos[0]);
  const std::size_t patterns = a.count("--patterns", 10000);
  const std::size_t seed = a.count("--seed", 1);
  const std::size_t show = a.count("--show-undetected", 0);
  const auto t0 = std::chrono::steady_clock::now();
  auto fl = build_fault_list(nl);
  const std::size_t uncollapsed = fl.uncollapsed, unused = fl.unused;
  FaultSimulator sim(nl, std::move(fl));
  const auto r = run_random_patterns(sim, patterns, seed);
  const double secs = seconds_since(t0);
  const bool stopped = r.patterns < patterns && r.detected < r.faults;
  s.print("design        %s\n", nl.name.c_str());
  s.print("faults        %zu collapsed (%zu uncollapsed, %zu in unobservable logic left out)\n", r.faults,
          uncollapsed, unused);
  s.print("patterns      %zu random%s\n", r.patterns, stopped ? " (stopped: no new detections)" : "");
  s.print("detected      %zu\n", r.detected);
  s.print("coverage      %.2f%% collapsed, %.2f%% uncollapsed\n", 100 * r.coverage, 100 * r.coverage_uncollapsed);
  s.print("time          %.3f s\n", secs);
  Json& j = s.result();
  j["design"] = nl.name;
  j["faults_collapsed"] = r.faults;
  j["faults_uncollapsed"] = uncollapsed;
  j["faults_unobservable"] = unused;
  j["patterns"] = r.patterns;
  j["stopped_early"] = stopped;
  j["detected"] = r.detected;
  j["coverage_collapsed_pct"] = 100 * r.coverage;
  j["coverage_uncollapsed_pct"] = 100 * r.coverage_uncollapsed;
  j["time_s"] = secs;
  Json& und = j["undetected"] = Json::array();
  std::size_t shown = 0;
  for (std::size_t i = 0; i < r.faults && shown < show; ++i)
    if (sim.status(i) == FaultStatus::Undetected) {
      if (!shown++) s.print("undetected:\n");
      const auto d = describe(nl, sim.fault_list().faults[i]);
      s.print("  %s\n", d.c_str());
      und.push_back(d);
    }
  return 0;
}

// ---- testability ----
int cmd_testability(Session& s, const Args& a) {
  const auto nl = load_netlist(s, a.pos[0]);
  const std::size_t top = a.count("--top", 20);
  const auto sc = compute_scoap(nl);
  const auto c = compute_cop(nl);
  // Rank nets by their harder stem fault under random patterns (COP detection probability).
  // Nets nothing can observe are reported as a count; listing them is not useful.
  std::vector<std::pair<double, GateId>> rank;
  std::size_t unobservable = 0;
  for (GateId g = 0; g < nl.size(); ++g) {
    const auto t = nl.gate(g).type;
    if (t == GateType::Const0 || t == GateType::Const1) continue;
    if (sc.co[g] >= kScoapInf) {
      ++unobservable;
      continue;
    }
    rank.emplace_back(std::min(c.detect_sa0(g), c.detect_sa1(g)), g);
  }
  std::sort(rank.begin(), rank.end());
  auto fmt = [](std::uint32_t v) { return v >= kScoapInf ? std::string("inf") : std::to_string(v); };
  auto num = [](std::uint32_t v) { return v >= kScoapInf ? Json() : Json(v); };
  s.print("%zu hardest nets to test with random patterns (lowest COP detection probability first)\n",
          std::min(top, rank.size()));
  s.print("%zu nets reach no output or flop and are not listed\n\n", unobservable);
  s.print("%-28s %6s %6s %6s %9s %9s %10s\n", "net", "CC0", "CC1", "CO", "P(1)", "P(obs)", "P(detect)");
  Json& j = s.result();
  j["design"] = nl.name;
  j["unobservable_nets"] = unobservable;
  Json& rows = j["nets"] = Json::array();
  for (std::size_t i = 0; i < rank.size() && i < top; ++i) {
    const auto g = rank[i].second;
    s.print("%-28s %6s %6s %6s %9.4f %9.4f %10.2e\n", nl.gate(g).name.c_str(), fmt(sc.cc0[g]).c_str(),
            fmt(sc.cc1[g]).c_str(), fmt(sc.co[g]).c_str(), c.p1[g], c.obs[g], rank[i].first);
    Json row;
    row["net"] = nl.gate(g).name;
    row["cc0"] = num(sc.cc0[g]);
    row["cc1"] = num(sc.cc1[g]);
    row["co"] = num(sc.co[g]);
    row["p1"] = c.p1[g];
    row["p_obs"] = c.obs[g];
    row["p_detect"] = rank[i].first;
    rows.push_back(std::move(row));
  }
  return 0;
}

}  // namespace

// ---- scan ----
ScanRun scan_design(Session& s, Design& d, const ScanConfig& cfg, bool verify, const Elaboration& before,
                    const std::string& out_name, Json& j) {
  const Library& lib = *s.library();
  const auto t0 = std::chrono::steady_clock::now();
  ScanRun run;
  run.r = insert_scan(d, lib, cfg);
  const auto& r = run.r;
  std::size_t longest = 0;
  for (const auto& c : r.chains) longest = std::max(longest, c.cells.size());
  s.print("design        %s\n", d.name.c_str());
  if (s.sdc()) {
    held_inputs(s, Args(), before.netlist);  // the summary and its warnings
    check_clocks(s, before.netlist);
  }
  s.print("scan flops    %zu (%zu replaced, %zu already scan cells), %zu left off\n", r.scanned(), r.replaced,
          r.restitched, r.excluded.size());
  s.print("chains        %zu, longest %zu\n", r.chains.size(), longest);
  for (const auto& [inst, why] : r.excluded) s.print("  left off %s: %s\n", inst.c_str(), why.c_str());
  for (const auto& w : r.warnings) s.warn(w);
  j["design"] = d.name;
  j["scan_flops"] = r.scanned();
  j["replaced"] = r.replaced;
  j["already_scan"] = r.restitched;
  j["scan_enable"] = r.se_port;
  Json& ex = j["left_off"] = Json::array();
  for (const auto& [inst, why] : r.excluded) {
    Json e;
    e["instance"] = inst;
    e["reason"] = why;
    ex.push_back(std::move(e));
  }
  Json& jc = j["chains"] = Json::array();
  for (const auto& c : r.chains) {
    Json x;
    x["name"] = c.name;
    x["scan_in"] = c.si_port;
    x["scan_out"] = c.so_port;
    x["clock"] = c.clock;
    x["falling_edge"] = c.falling_edge;
    x["length"] = c.cells.size();
    jc.push_back(std::move(x));
  }
  j["longest"] = longest;
  if (verify) {
    const auto after = elaborate(d, &lib, out_name);
    const auto m = verify_mission_mode(before, after, r);
    s.print("check         mission mode %s", m.ok ? "unchanged" : "CHANGED: ");
    if (!m.ok) s.print("%s", m.message.c_str());
    const auto sh = verify_shift(after, r);
    s.print(", shift %s\n", sh.ok ? "ok on every chain" : ("FAILED: " + sh.message).c_str());
    run.ok = m.ok && sh.ok;
    j["mission_mode_ok"] = m.ok;
    if (!m.ok) j["mission_mode_message"] = m.message;
    j["shift_ok"] = sh.ok;
    if (!sh.ok) j["shift_message"] = sh.message;
  }
  const double secs = seconds_since(t0);
  s.print("time          %.3f s\n", secs);
  j["time_s"] = secs;
  return run;
}

DefOrder def_order_option(const Args& a) {
  const std::string v = a.text("--def-order", "floating");
  if (v == "floating") return DefOrder::Floating;
  if (v == "ordered") return DefOrder::Ordered;
  throw UsageError("--def-order expects floating or ordered, got '" + v + "'");
}

void write_scan_files(Session& s, const Design& d, const ScanResult& r, const ScanFiles& f, Json& j) {
  if (!f.def.empty()) {
    write_text_file(s, f.def, [&](std::ostream& o) { write_def_scanchains(o, d, r, f.def_order); });
    j["def"] = f.def;
  }
  if (!f.stil.empty()) {
    write_text_file(s, f.stil, [&](std::ostream& o) { write_stil_protocol(o, d, r); });
    j["stil_protocol"] = f.stil;
  }
  if (!f.tessent.empty()) {
    const std::string proc = f.tessent + ".testproc";
    write_text_file(s, f.tessent + ".dofile", [&](std::ostream& o) { write_tessent_dofile(o, d, r, proc); });
    write_text_file(s, proc, [&](std::ostream& o) { write_tessent_testproc(o, d, r); });
    j["tessent_dofile"] = f.tessent + ".dofile";
    j["tessent_testproc"] = proc;
  }
  if (!f.report.empty()) {
    write_text_file(s, f.report, [&](std::ostream& o) { write_scan_report(o, d, r); });
    j["report"] = f.report;
  }
}

namespace {

std::vector<OptionSpec> scan_insert_options() {
  return {
      {"--chains", "N", "total number of chains (at least one per clock domain)", "one per clock domain", false, {}},
      {"--max-length", "L", "or: longest chain allowed, rith picks the count", "no limit", false, {}},
      {"--se", "PORT", "scan enable port (reused if it exists)", "test_se", false, {}},
      {"--si-prefix", "NAME", "scan-in port prefix", "test_si", false, {}},
      {"--so-prefix", "NAME", "scan-out port prefix", "test_so", false, {}},
      {"--no-verify", "", "skip the mission-mode and shift checks (not recommended)", "", false, {}},
  };
}

ScanConfig scan_config(const Args& a) {
  ScanConfig cfg;
  cfg.chains = a.count("--chains", 0);
  cfg.max_length = a.count("--max-length", 0);
  cfg.se_port = a.text("--se", cfg.se_port);
  cfg.si_prefix = a.text("--si-prefix", cfg.si_prefix);
  cfg.so_prefix = a.text("--so-prefix", cfg.so_prefix);
  return cfg;
}

int cmd_scan(Session& s, const Args& a) {
  if (a.pos.empty()) return run_on_loaded(s, a, "scan");
  if (!s.library()) throw UsageError("scan needs the cell library: rith scan design.v --lib cells.lib -o out.v");
  const std::string in = a.pos[0];
  const std::string out = a.text("-o");
  if (out.empty()) throw UsageError("scan needs an output netlist: -o out.v");
  auto d = read_verilog_design_file(in);
  const auto before = elaborate(d, s.library(), in);
  for (const auto& w : before.netlist.warnings) s.warn(in + ": " + w);
  Json& j = s.result();
  const auto run = scan_design(s, d, scan_config(a), !a.has("--no-verify"), before, out, j);
  write_verilog_design_file(out, d);
  s.wrote(out);
  j["netlist"] = out;
  write_scan_files(s, d, run.r,
                   {a.text("--def"), a.text("--stil"), a.text("--tessent"), a.text("--report"), def_order_option(a)}, j);
  return run.ok ? 0 : 1;
}

}  // namespace

// ---- tpi ----
TpiResult tpi_select(Session& s, const Netlist& nl, TpiConfig cfg, const std::string& enable, Json& j,
                     const TpiChoice& m) {
  auto t0 = std::chrono::steady_clock::now();
  TpiResult r;
  std::string how;
  Json plugin_report = Json::object();
  if (m.builtin()) {
    cfg.refine_every = static_cast<std::size_t>(std::max(0LL, m.params.integer("refine-every", static_cast<long long>(cfg.refine_every))));
    cfg.shortlist = static_cast<std::size_t>(std::max(1LL, m.params.integer("shortlist", static_cast<long long>(cfg.shortlist))));
    r = select_test_points(nl, cfg);
    how = "greedy on COP" + (cfg.refine_every ? ", re-aimed by fault sim every " + std::to_string(cfg.refine_every) + " points" : std::string());
  } else {
    // A plugin's method: rith checks its points and scores them with the same COP cost.
    plugin::TpiRequest req;
    req.netlist = &nl;
    req.max_points = cfg.max_points;
    req.patterns = cfg.patterns;
    req.observe = cfg.observe;
    req.control = cfg.control;
    req.candidates = plugin::tpi_candidates(nl, cfg.allowed);
    auto ctx = plugin_context(s, cfg.seed, m.params, plugin_report);
    r.points = m.method->select(req, ctx);
    plugin::check_test_points(req, r.points, m.method->name);
    for (std::size_t k = 0; k <= r.points.size(); ++k)
      r.cost.push_back(tpi_cost(nl, compute_cop_with(nl, std::span<const TestPoint>(r.points.data(), k)), cfg.patterns));
    how = "method " + m.method->name + " from " + plugin::owner_of("tpi method " + m.method->name) + ", scored by COP";
  }
  const double select_s = seconds_since(t0);
  s.print("design        %s (%zu gates, %zu flops)\n", nl.name.c_str(), nl.size(), nl.flops().size());
  s.print("test points   %zu chosen in %.2f s (%s; cost = expected escapes after %zu patterns)\n",
          r.points.size(), select_s, how.c_str(), cfg.patterns);
  s.print("\n  #  kind        net                              expected escapes\n");
  s.print("  -  -           -                                %.1f\n", r.cost[0]);
  j["design"] = nl.name;
  j["method"] = m.method->name;
  j["method_from"] = plugin::owner_of("tpi method " + m.method->name);
  if (!m.params.values().empty()) {
    Json& jp = j["params"] = Json::object();
    for (const auto& [k, v] : m.params.values()) jp[k] = v;
  }
  if (plugin_report.size()) j["plugin"] = plugin_report;
  j["expected_escapes_before"] = r.cost[0];
  Json& pts = j["points"] = Json::array();
  for (std::size_t k = 0; k < r.points.size(); ++k) {
    const std::string kind(to_string(r.points[k].kind));
    s.print("%3zu  %-10s  %-32s %.1f\n", k + 1, kind.c_str(), nl.gate(r.points[k].net).name.c_str(), r.cost[k + 1]);
    Json p;
    p["kind"] = kind;
    p["net"] = nl.gate(r.points[k].net).name;
    p["expected_escapes"] = r.cost[k + 1];
    pts.push_back(std::move(p));
  }
  t0 = std::chrono::steady_clock::now();
  const auto before = random_coverage(nl, {}, cfg.patterns, cfg.seed, enable);
  const auto after = random_coverage(nl, r.points, cfg.patterns, cfg.seed, enable);
  s.print("\nfault simulation, %zu random patterns, faults of the original logic (%zu):\n", cfg.patterns,
          before.faults);
  s.print("  before  %.2f%% (%zu undetected)\n", 100 * before.coverage(), before.faults - before.detected);
  s.print("  after   %.2f%% (%zu undetected)   [%.2f s]\n", 100 * after.coverage(), after.faults - after.detected,
          seconds_since(t0));
  j["select_time_s"] = select_s;
  j["random_patterns"] = cfg.patterns;
  j["faults"] = before.faults;
  j["coverage_before_pct"] = 100 * before.coverage();
  j["coverage_after_pct"] = 100 * after.coverage();
  j["undetected_before"] = before.faults - before.detected;
  j["undetected_after"] = after.faults - after.detected;
  return r;
}

bool tpi_insert_design(Session& s, Design& d, const Netlist& nl, const TpiResult& r, const std::string& enable,
                       const std::string& clock, const Elaboration& before, const std::string& out_name, Json& j) {
  std::vector<std::pair<std::string, TpKind>> pts;
  for (const auto& p : r.points) pts.emplace_back(nl.gate(p.net).name, p.kind);
  TpDesignConfig dc;
  dc.enable = enable;
  dc.clock = clock;
  const auto ins = insert_test_points(d, *s.library(), pts, dc);
  for (const auto& w : ins.warnings) s.warn(w);
  ScanResult tie;  // mission-mode check with the test point enable held at 0
  tie.se_port = enable;
  const auto m = verify_mission_mode(before, elaborate(d, s.library(), out_name), tie);
  s.print("\ninserted      %zu flops and %zu gates, clocked by %s; mission mode (%s = 0) %s\n", ins.flops, ins.gates,
          ins.clock.c_str(), enable.c_str(), m.ok ? "unchanged" : ("CHANGED: " + m.message).c_str());
  j["inserted_flops"] = ins.flops;
  j["inserted_gates"] = ins.gates;
  j["clock"] = ins.clock;
  j["enable"] = enable;
  j["mission_mode_ok"] = m.ok;
  if (!m.ok) j["mission_mode_message"] = m.message;
  return m.ok;
}

namespace {

int cmd_tpi(Session& s, const Args& a) {
  if (a.pos.empty()) return run_on_loaded(s, a, "tpi");
  const std::string in = a.pos[0];
  const bool design_mode = s.library() && is_verilog(in);
  Design d;
  Netlist nl;
  std::vector<char> allowed;
  if (design_mode) {
    d = read_verilog_design_file(in);
    nl = elaborate(d, s.library(), in).netlist;
    // Test points go on real nets of the netlist, not inside cells.
    allowed.assign(nl.size(), 0);
    for (GateId g = 0; g < nl.size(); ++g) allowed[g] = d.find_net(nl.gate(g).name) != kNoNet;
    for (const auto& w : nl.warnings) s.warn(in + ": " + w);
  } else {
    nl = load_netlist(s, in);
  }
  if (a.has("--observe-only") && a.has("--control-only"))
    throw UsageError("--observe-only and --control-only cannot be used together");
  TpiConfig cfg;
  cfg.max_points = a.count("--points", 16);
  cfg.patterns = a.count("--patterns", 32768);
  cfg.observe = !a.has("--control-only");
  cfg.control = !a.has("--observe-only");
  cfg.allowed = allowed;
  cfg.seed = a.count("--seed", 1);
  if (a.has("--cop-only")) cfg.refine_every = 0;
  const std::string enable = a.text("--enable", "tp_en");
  Json& j = s.result();
  const auto r = tpi_select(s, nl, cfg, enable, j, tpi_choice(a));

  const std::string out = a.text("-o");
  if (out.empty()) return 0;
  j["netlist"] = out;
  if (design_mode) {
    const auto el_before = elaborate(d, s.library(), in);
    const bool ok = tpi_insert_design(s, d, nl, r, enable, a.text("--clock"), el_before, out, j);
    write_verilog_design_file(out, d);
    s.wrote(out, " (run 'rith scan' on it to put the new flops on chains)");
    return ok ? 0 : 1;
  }
  write_netlist_file(out, apply_test_points(nl, r.points, enable));
  s.wrote(out);
  return 0;
}

}  // namespace

// ---- atpg ----
AtpgRun atpg_run(Session& s, const Loaded& loaded, const AtpgRequest& req, Json& j) {
  const Netlist& nl = loaded.nl;
  AtpgConfig cfg = req.cfg;
  // STIL patterns: find the chains, and hold scan enable off in capture.
  TraceConfig tc;
  TraceResult tr;
  const bool chains = !req.stil_file.empty() || !req.testbench_file.empty() || req.through_chains;
  if (chains) {
    tr = find_chains(nl, req.chains, tc);
    if (tr.chains.empty())
      throw std::runtime_error(std::string(req.stil_file.empty() && !req.testbench_file.empty() ? "--testbench" : "--stil") +
                               ": no scan chains found from scan enable " + tc.se_port);
    if (const auto it = cfg.hold.find(tc.se_port); it != cfg.hold.end() && it->second == tc.se_active_high)
      s.warn("scan enable " + tc.se_port + " is held at " + (it->second ? "1" : "0") +
             " (--tie or SDC set_case_analysis); ATPG drives it, off in capture and on in shift");
    cfg.hold[tc.se_port] = !tc.se_active_high;
  }
  check_clocks(s, nl);
  // Asynchronous resets: held off in capture (unless --tie says otherwise); the
  // STIL reset test turns them on.
  std::vector<GateId> untraced;
  std::map<std::string, bool> resets;
  for (const auto& [name, v] : async_inputs(nl, &untraced))
    if (cfg.hold.emplace(name, v).second) resets.emplace(name, v);
  if (!untraced.empty())
    s.err() << "warning: " << untraced.size() << " flop(s), such as " << nl.gate(untraced.front()).name
            << ", have an asynchronous set/reset driven by logic, not an input; it is not held off, and a\n"
            << "         pattern that turns it on in capture may not match the tester\n";
  std::vector<CellPin> pins;
  if (req.pin_faults) {
    pins = loaded.cell_pins.empty() ? gate_pins(nl) : loaded.cell_pins;
    cfg.pins = &pins;
  }
  Json plugin_report = Json::object();
  if (req.heuristic || req.fault_list)
    plugin::apply_to_atpg(cfg, req.heuristic, req.fault_list, plugin_context(s, cfg.seed, req.params, plugin_report));
  const auto t0 = std::chrono::steady_clock::now();
  AtpgRun run;
  run.chains = chains;
  run.r = run_atpg(nl, cfg);
  const auto& r = run.r;
  const double secs = seconds_since(t0);
  s.print("design        %s (%zu gates, %zu inputs, %zu scan cells)\n", nl.name.c_str(), nl.size(),
          nl.inputs().size(), nl.flops().size());
  if (req.pin_faults)
    s.print("faults        %zu collapsed, %zu on cell pins and ports (%s)\n", r.faults, r.uncollapsed,
            loaded.cell_pins.empty() ? "each gate is a cell" : "library cells");
  else if (req.fault_list)
    s.print("faults        %zu collapsed, %zu uncollapsed (fault list %s from %s)\n", r.faults, r.uncollapsed,
            req.fault_list->name.c_str(), plugin::owner_of("fault list " + req.fault_list->name).c_str());
  else
    s.print("faults        %zu collapsed, %zu uncollapsed\n", r.faults, r.uncollapsed);
  s.print("detected      %zu\n", r.detected);
  s.print("redundant     %zu (proved untestable)\n", r.redundant);
  if (cfg.sat_conflicts)
    s.print("aborted       %zu (backtrack limit %zu, then SAT with %llu conflicts)\n", r.aborted, cfg.backtrack_limit,
            static_cast<unsigned long long>(cfg.sat_conflicts));
  else
    s.print("aborted       %zu (backtrack limit %zu, no SAT)\n", r.aborted, cfg.backtrack_limit);
  s.print("coverage      %.2f%% fault coverage, %.2f%% fault efficiency (uncollapsed)\n", 100 * r.coverage(),
          100 * r.efficiency());
  if (cfg.sat_conflicts)
    s.print("sat           %zu faults PODEM aborted: %zu detected, %zu proved redundant\n", r.sat_calls,
            r.sat_detected, r.sat_redundant);
  if (r.seed_patterns_kept || (req.heuristic && req.heuristic->seed_patterns))
    s.print("patterns      %zu (%zu from %s, %zu random and %zu PODEM/SAT before compaction)\n", r.patterns.size(),
            r.seed_patterns_kept, req.heuristic ? req.heuristic->name.c_str() : "seeds", r.random_patterns_kept,
            r.deterministic_patterns);
  else
    s.print("patterns      %zu (%zu random and %zu PODEM/SAT before compaction)\n", r.patterns.size(),
            r.random_patterns_kept, r.deterministic_patterns);
  if (cfg.merge_tries)
    s.print("merging       %zu faults added to tests in %zu tries (dynamic compaction)\n", r.merged, r.merge_tries);
  s.print("backtracks    %zu\n", r.backtracks);
  const std::string engine = cfg.learning ? "PODEM + SOCRATES learning (" + std::to_string(r.learned) +
                                                " learned implications) + unique sensitization"
                                          : "plain PODEM";
  s.print("engine        %s\n", engine.c_str());
  if (req.heuristic)
    s.print("heuristic     %s from %s\n", req.heuristic->name.c_str(),
            plugin::owner_of("atpg heuristic " + req.heuristic->name).c_str());
  s.print("time          %.2f s\n", secs);
  j["design"] = nl.name;
  if (req.heuristic) j["heuristic"] = req.heuristic->name;
  if (req.fault_list) j["fault_list"] = req.fault_list->name;
  if (!req.params.values().empty()) {
    Json& jp = j["params"] = Json::object();
    for (const auto& [k, v] : req.params.values()) jp[k] = v;
  }
  if (plugin_report.size()) j["plugin"] = plugin_report;
  if (r.seed_patterns_kept) j["seed_patterns_kept"] = r.seed_patterns_kept;
  j["gates"] = nl.size();
  j["inputs"] = nl.inputs().size();
  j["scan_cells"] = nl.flops().size();
  j["faults_collapsed"] = r.faults;
  j["faults_uncollapsed"] = r.uncollapsed;
  j["detected"] = r.detected;
  j["redundant"] = r.redundant;
  j["aborted"] = r.aborted;
  j["coverage_pct"] = 100 * r.coverage();
  j["efficiency_pct"] = 100 * r.efficiency();
  j["patterns"] = r.patterns.size();
  j["random_patterns_kept"] = r.random_patterns_kept;
  j["deterministic_patterns"] = r.deterministic_patterns;
  j["merge_tries"] = r.merge_tries;
  j["merged"] = r.merged;
  j["backtracks"] = r.backtracks;
  j["backtrack_limit"] = cfg.backtrack_limit;
  j["sat_conflicts"] = static_cast<unsigned long long>(cfg.sat_conflicts);
  if (cfg.sat_conflicts) {
    j["sat_calls"] = r.sat_calls;
    j["sat_detected"] = r.sat_detected;
    j["sat_redundant"] = r.sat_redundant;
  }
  j["engine"] = engine;
  j["learned_implications"] = r.learned;
  j["time_s"] = secs;
  for (const auto& e : r.errors) {
    s.err() << "internal error: " << e << "\n";
    j["internal_errors"].push_back(e);
  }
  run.ok = r.errors.empty();
  Json& ab = j["aborted_faults"] = Json::array();
  std::size_t shown = 0;
  for (std::size_t i = 0; i < r.faults && shown < req.show_aborted; ++i)
    if (r.status[i] == AtpgOutcome::Aborted) {
      if (!shown++) s.print("aborted:\n");
      const auto d = describe(nl, r.fault_list.faults[i]);
      s.print("  %s\n", d.c_str());
      ab.push_back(d);
    }
  if (!req.patterns_file.empty()) {
    write_text_file(s, req.patterns_file, [&](std::ostream& o) { write_patterns(o, nl, r.patterns); });
    j["patterns_file"] = req.patterns_file;
  }
  std::vector<char> chain_credit, on_chain;
  if (chains) {
    on_chain.assign(nl.size(), 0);
    for (const auto& c : tr.chains)
      for (const auto& cell : c.cells) on_chain[cell.flop] = 1;
    StilConfig sc;
    sc.se_port = tc.se_port;
    sc.se_active_high = tc.se_active_high;
    sc.hold = req.cfg.hold;
    sc.hold.insert(resets.begin(), resets.end());
    sc.resets = resets;
    sc.cell_names = loaded.inst_of;
    Json& st = j["stil"];
    if (!req.stil_file.empty()) {
      StilSummary sum;
      write_text_file(s, req.stil_file,
                      [&](std::ostream& o) { sum = write_stil_patterns(o, nl, tr, r.patterns, sc); });
      s.print("stil          %s: chain test + %s%zu patterns, %zu chain(s), longest %zu, %zu tester cycles\n",
              req.stil_file.c_str(), sum.reset_test ? "reset test + " : "", sum.patterns, sum.chains, sum.longest,
              sum.tester_cycles);
      st["file"] = req.stil_file;
      st["reset_test"] = sum.reset_test;
      st["patterns"] = sum.patterns;
      st["chains"] = sum.chains;
      st["longest"] = sum.longest;
      st["tester_cycles"] = sum.tester_cycles;
    } else {
      s.print("chains        %zu traced from %s, scan enable held off in capture\n", tr.chains.size(),
              tc.se_port.c_str());
      st["chains"] = tr.chains.size();
    }
    if (!req.testbench_file.empty()) {
      TestbenchConfig tb;
      tb.ports = loaded.ports;
      write_text_file(s, req.testbench_file,
                      [&](std::ostream& o) { write_verilog_testbench(o, nl, tr, r.patterns, sc, tb); });
      s.print("testbench     %s: Verilog, the same cycles as the STIL patterns (simulate with the netlist)\n",
              req.testbench_file.c_str());
      j["testbench"] = req.testbench_file;
    }
    // Faults on the scan paths: the capture patterns cannot see them (scan
    // enable is off), the chain test can.
    std::vector<Fault> left;
    std::vector<std::size_t> idx;
    for (std::size_t i = 0; i < r.faults; ++i)
      if (r.status[i] != AtpgOutcome::Detected) {
        left.push_back(r.fault_list.faults[i]);
        idx.push_back(i);
      }
    auto credit = chain_test_detects(nl, tr, sc, left);
    std::size_t n = 0, w = 0;
    chain_credit.assign(r.faults, 0);
    for (std::size_t k = 0; k < left.size(); ++k)
      if (credit[k]) ++n, w += r.fault_list.weight[idx[k]], chain_credit[idx[k]] = 1;
    // The rest: simulate the whole file, shifting each pattern's real data
    // (a stuck scan enable pin on one cell shows only then).
    std::vector<Fault> rest_f;
    std::vector<std::size_t> rest_k;
    for (std::size_t k = 0; k < left.size(); ++k)
      if (!credit[k]) rest_f.push_back(left[k]), rest_k.push_back(k);
    const auto shift_credit = stil_detects(nl, tr, sc, r.patterns, rest_f);
    std::size_t n_shift = 0;
    for (std::size_t m = 0; m < rest_f.size(); ++m)
      if (shift_credit[m]) {
        const std::size_t k = rest_k[m];
        credit[k] = 1;
        ++n_shift, w += r.fault_list.weight[idx[k]], chain_credit[idx[k]] = 1;
      }
    const double cov = 100.0 * static_cast<double>(r.detected_uncollapsed + w) / static_cast<double>(r.uncollapsed);
    s.print("chain test    detects %zu of the %zu faults capture patterns do not (scan paths)\n", n, left.size());
    if (sc.resets.empty())
      s.print("shifting      detects %zu more while loading and unloading the patterns\n", n_shift);
    else
      s.print("shifting      detects %zu more in the reset test and while loading and unloading the patterns\n",
              n_shift);
    s.print("coverage      %.2f%% fault coverage with the chain test (uncollapsed)\n", cov);
    st["scan_enable"] = tc.se_port;
    st["scan_enable_active_high"] = tc.se_active_high;
    st["chain_test_detects"] = n;
    st["shift_detects"] = n_shift;
    st["coverage_with_chain_test_pct"] = cov;
    Json& rest = st["not_by_chain_test"] = Json::array();
    for (std::size_t k = 0; k < left.size(); ++k)
      if (!credit[k]) {
        const auto d = describe(nl, left[k]);
        if (req.show_chain_left) s.print("  not by chain test: %s\n", d.c_str());
        rest.push_back(d);
      }
    run.trace = std::move(tr);
    run.stil = std::move(sc);
    run.coverage_with_chain_test = cov;
  }
  if (req.pin_faults) {
    const FaultClasses c = classify_faults(nl, r, cfg, chain_credit, on_chain);
    s.print("classes       DS %zu, DI %zu, UD %zu, AU %zu, ND %zu (TetraMAX classes, %zu faults)\n", c.ds, c.di,
            c.ud, c.au, c.nd, c.total());
    s.print("test coverage %.2f%% (DS + DI over all but UD), fault coverage %.2f%%\n", 100 * c.test_coverage(),
            100 * c.fault_coverage());
    const auto& fl = r.fault_list;
    if (fl.tied || fl.unused || fl.unmodeled)
      s.print("              of these: %zu tied off, %zu in unobservable logic (UD); %zu on pins not modeled (ND)\n",
              fl.tied, fl.unused, fl.unmodeled);
    Json& jc = j["fault_classes"];
    jc["DS"] = c.ds;
    jc["DI"] = c.di;
    jc["UD"] = c.ud;
    jc["AU"] = c.au;
    jc["ND"] = c.nd;
    jc["total"] = c.total();
    jc["test_coverage_pct"] = 100 * c.test_coverage();
    jc["fault_coverage_pct"] = 100 * c.fault_coverage();
    jc["tied"] = fl.tied;
    jc["unused"] = fl.unused;
    jc["unmodeled"] = fl.unmodeled;
    run.has_classes = true;
    run.classes = c;
  }
  j["fault_model"] = req.pin_faults ? "pins" : "nets";
  return run;
}

int trace_fault(Session& s, const Netlist& nl, const std::string& t, const Args& a) {
  // Trace PODEM on one fault, named as `describe` prints it, e.g. "n12 SA0".
  const auto fl = build_fault_list(nl, false);
  for (const auto& f : fl.faults)
    if (describe(nl, f) == t) {
      const bool learning = !a.has("--plain");
      Podem podem(nl, learning);
      PodemConfig pc;
      pc.trace = true;
      pc.learning = learning;
      pc.backtrack_limit = a.count("--backtracks", 1000);
      const auto r = podem.generate(f, pc);
      Json& j = s.result();
      j["fault"] = t;
      j["outcome"] = std::string(to_string(r.outcome));
      j["decisions"] = r.decisions;
      j["backtracks"] = r.backtracks;
      j["trace"] = names(r.trace);
      for (const auto& line : r.trace) s.print("%s\n", line.c_str());
      s.print("%zu decisions, %zu backtracks\n", r.decisions, r.backtracks);
      return 0;
    }
  throw std::runtime_error("no fault named '" + t + "' (use the form 'net SA0' or 'net -> gate.inK SA1')");
}

namespace {

int cmd_atpg(Session& s, const Args& a) {
  if (a.pos.empty()) return run_on_loaded(s, a, "atpg");
  const Loaded loaded = load_with_cells(s, a.pos[0]);
  const Netlist& nl = loaded.nl;
  if (const auto t = a.text("--trace"); !t.empty()) return trace_fault(s, nl, t, a);
  AtpgRequest req;
  req.cfg = atpg_config(a);
  req.patterns_file = a.text("-o");
  req.stil_file = a.text("--stil");
  req.testbench_file = a.text("--testbench");
  req.chains = chain_search(a);
  req.cfg.hold = req.chains.tie = held_inputs(s, a, nl);
  req.show_aborted = a.count("--show-aborted", 0);
  req.show_chain_left = a.has("--show-chain-left");
  req.pin_faults = pin_faults_option(a);
  atpg_plugin_options(a, req);
  return atpg_run(s, loaded, req, s.result()).ok ? 0 : 1;
}

std::vector<OptionSpec> concat(std::vector<OptionSpec> a, const std::vector<OptionSpec>& b) {
  a.insert(a.end(), b.begin(), b.end());
  return a;
}

}  // namespace

void add_builtin_commands() {
  register_command({"stats", "<netlist>", "print size, depth and gate mix", "", "inspect", 1, 1, {},
                    {"rith stats circuits/iscas85/c17.bench", "rith stats design.v --lib cells.lib"}, cmd_stats});
  register_command({"convert", "<in> <out>", "convert between .bench and .v",
                    "Converting a library netlist to .bench, or to .v without --cells, flattens every cell into basic gates.",
                    "inspect", 2, 2,
                    {{"--cells", "", "Verilog to Verilog keeping the library cells, ports and buses (as scan insertion writes a netlist back)", "", false, {}}},
                    {"rith convert c17.bench c17.v", "rith convert dc_netlist.v clean.v --cells"}, cmd_convert});
  register_command(
      {"equiv", "<a> <b>", "random-simulation equivalence check (full-scan view)",
       "Simulates both netlists on random inputs, with flops as inputs and outputs, matched by name. "
       "'No difference found' means none was seen; it is not a proof. Exit code 1 if they differ.\n"
       "The old form 'rith equiv a b BLOCKS' still works.",
       "inspect", 2, 3,
       {{"--blocks", "N", "blocks of 64 random patterns", "256", false, {}},
        {"--seed", "S", "random seed", "1", false, {}},
        {"--tie", "PORT=0|1", "hold an input at a value in both netlists (e.g. scan enable off)", "", true, {}},
        {"--ignore", "PORT", "port that may exist in only one netlist", "", true, {}}},
       {"rith equiv before.v after.v --lib cells.lib --tie test_se=0 --ignore test_si1"}, cmd_equiv});
  register_command({"chains", "<netlist>", "trace the scan chains already in a netlist",
                    "Exit code 1 if no chain is found.", "inspect", 1, 1,
                    concat(chain_search_options(),
                           {{"--tie", "PORT=0|1", "hold an input at a value during shift", "", true, {}},
                            {"--cells", "", "list every cell of every chain", "", false, {}},
                            {"--show-off", "N", "list up to N flops that are on no chain", "10", false, {}}}),
                    {"rith chains s9234_scan.v --lib cells.lib --cells"}, cmd_chains});
  register_command({"faultsim", "<netlist>", "random-pattern stuck-at fault simulation",
                    "Stops early if a long stretch of patterns finds nothing new.", "inspect", 1, 1,
                    {{"--patterns", "N", "random patterns to try", "10000", false, {}},
                     {"--seed", "S", "random seed", "1", false, {}},
                     {"--show-undetected", "N", "list up to N undetected faults", "0", false, {}}},
                    {"rith faultsim s9234.bench --show-undetected 3"}, cmd_faultsim});
  register_command({"testability", "<netlist>", "SCOAP/COP; lists the hardest-to-test nets", "", "inspect", 1, 1,
                    {{"--top", "N", "how many nets to list", "20", false, {}}},
                    {"rith testability s9234.bench --top 5"}, cmd_testability});
  register_command(
      {"tpi", "[<netlist>]", "test point insertion (greedy, COP + fault sim)",
       "With no netlist, works on the design loaded with 'load'. With a .bench file (or no --lib) the points are added as basic gates. With Verilog and --lib they go on "
       "real nets, are built from library cells, and mission mode is checked with the enable at 0; run 'rith scan' "
       "next to put the new flops on chains.",
       "dft", 0, 1,
       {{"--points", "K", "most test points to add", "16", false, {}},
        {"--patterns", "N", "random patterns the cost and the before/after check assume", "32768", false, {}},
        {"--seed", "S", "random seed", "1", false, {}},
        {"--observe-only", "", "only observe points", "", false, {}},
        {"--control-only", "", "only control points", "", false, {}},
        {"--cop-only", "", "pure COP greedy, no fault-sim re-aiming", "", false, {}},
        {"-o", "FILE", "write the netlist with the points added", "report only", false, {"--output"}},
        {"--enable", "NAME", "test point enable input", "tp_en", false, {}},
        {"--clock", "PORT", "(Verilog + lib) clock for the new observe flops", "the busiest clock", false, {}},
        {"--method", "NAME", "how points are chosen: greedy, or a plugin's method (see 'rith plugins')", "greedy", false, {}},
        {"--param", "NAME=VALUE", "a parameter of the chosen method; repeatable", "", true, {}}},
       {"rith tpi s9234.bench --points 4 -o s9234_tp.bench",
        "rith --plugin ./mytpi.so tpi s9234.bench --method mytpi --param depth=3",
        "rith tpi s9234.v --lib cells.lib --points 16 -o s9234_tp.v"},
       cmd_tpi});
  register_command({"scan", "[<netlist.v>]", "insert mux-D scan chains, keep cell names",
                    "Needs --lib. With no netlist, works on the design loaded with 'load'. Checks that mission mode is unchanged (scan enable off) and that every chain "
                    "shifts; exit code 1 if either fails.",
                    "dft", 0, 1,
                    concat({{"-o", "FILE", "the scan-inserted netlist (required with a file)", "", false, {"--output"}}},
                           concat(scan_insert_options(),
                                  {{"--def", "FILE", "DEF SCANCHAINS for place and route", "", false, {}},
                                   {"--def-order", "floating|ordered",
                                    "DEF chain lists: floating (Innovus, ICC2) or one ordered list (OpenROAD scan_opt)",
                                    "floating", false, {}},
                                   {"--stil", "FILE", "STIL protocol file (TestMAX / TetraMAX)", "", false, {}},
                                   {"--tessent", "PREFIX", "PREFIX.dofile and PREFIX.testproc for Tessent", "", false,
                                    {}},
                                   {"--report", "FILE", "text report of every chain and cell", "", false, {}}})),
                    {"rith scan s9234.v --lib cells.lib -o s9234_scan.v --chains 4 --stil s9234.spf"}, cmd_scan});
  register_command(
      {"atpg", "[<netlist>]", "stuck-at test generation (random + PODEM + SAT)",
       "With no netlist, works on the design loaded with 'load'. Full-scan view: every flop is a scan cell. With --stil the chains are traced from the scan enable and the "
       "patterns are written as STIL, starting with a chain test. --testbench writes the same patterns as a Verilog "
       "testbench, to check them on the netlist in any simulator (Icarus, VCS) with the library's cell models.",
       "dft", 0, 1,
       concat(atpg_engine_options(),
              concat({{"-o", "FILE", "write the patterns in rith's own format", "", false, {"--output"}},
                      {"--stil", "FILE", "write STIL patterns through the scan chains", "", false, {}},
                      {"--testbench", "FILE", "write a Verilog testbench that applies the same cycles (chain test, "
                       "reset test, patterns) to the netlist in a simulator", "", false, {}}},
                     concat(chain_search_options(),
                            {{"--show-chain-left", "", "with --stil: list faults the chain test does not catch", "",
                              false, {}},
                             {"--trace", "FAULT", "explain PODEM on one fault, e.g. \"11 SA0\"", "", false, {}}}))),
       {"rith atpg s9234.bench --show-aborted 3 -o s9234.pat",
        "rith atpg s9234_scan.v --lib cells.lib --stil s9234.stil --tie rst_n=1",
        "rith atpg s9234_scan.v --lib cells.lib --stil s9234.stil --testbench s9234_tb.v",
        "rith atpg c17.bench --trace \"11 SA0\""},
       cmd_atpg});
}

}  // namespace rith::cli::detail
