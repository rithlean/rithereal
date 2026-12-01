// SPDX-License-Identifier: Apache-2.0
#include "rith/stil.hpp"

#include <algorithm>
#include <bit>
#include <ostream>
#include <set>
#include <stdexcept>

#include "rith/sim.hpp"

namespace rith {
namespace {

std::string q(const std::string& s) {
  std::string r = "\"";
  for (char c : s) {
    if (c == '"' || c == '\\') r += '\\';
    r += c;
  }
  return r + "\"";
}

std::string group(const std::vector<std::string>& names) {
  std::string r = "'";
  for (std::size_t i = 0; i < names.size(); ++i) r += (i ? " + " : "") + q(names[i]);
  return r + "'";
}

// The input a flop's clock comes from, through buffers and inverters.
GateId clock_input(const Netlist& nl, GateId ff, bool& inverted) {
  GateId c = nl.gate(ff).clock;
  inverted = nl.gate(ff).falling_edge;
  while (c != kNoGate && (nl.gate(c).type == GateType::Buf || nl.gate(c).type == GateType::Not)) {
    if (nl.gate(c).type == GateType::Not) inverted = !inverted;
    c = nl.fanins(c)[0];
  }
  return c != kNoGate && nl.gate(c).type == GateType::Input ? c : kNoGate;
}

// The flush data, as scan-in characters: load 0 shifts 0011 repeated, load 1
// the inverse, so every cell and every scan-out sees both values even on a
// chain of one cell.
constexpr std::size_t kFlushLoads = 2;
char flush_bit(std::size_t load, std::size_t t) { return ((t % 4) < 2) == (load == 0) ? '0' : '1'; }

// Flops with an asynchronous clear or preset: position in nl.flops() and the gates.
struct AsyncFlop {
  std::size_t pos;
  GateId clear, preset;
};
std::vector<AsyncFlop> async_flops(const Netlist& nl) {
  std::vector<AsyncFlop> r;
  for (std::size_t i = 0; i < nl.flops().size(); ++i) {
    const Gate& g = nl.gate(nl.flops()[i]);
    if (g.async_clear != kNoGate || g.async_preset != kNoGate) r.push_back({i, g.async_clear, g.async_preset});
  }
  return r;
}

// The reset test: inputs as in capture with the resets on (clocks and scan
// enable off), and a load that puts every reset flop at the opposite of its
// reset value (a flop with both is loaded 1: clear wins).
struct ResetTest {
  TestCube cube;
  std::vector<int> pis;
};
ResetTest reset_test(const Netlist& nl, const StilConfig& cfg, const std::vector<int>& fixed,
                     const std::vector<char>& is_clock, GateId se) {
  const std::size_t pis = nl.inputs().size();
  ResetTest t{TestCube(pis + nl.flops().size(), 0), std::vector<int>(pis, 0)};
  for (std::size_t i = 0; i < pis; ++i) {
    const GateId g = nl.inputs()[i];
    if (fixed[i] >= 0) t.pis[i] = fixed[i];
    if (auto it = cfg.resets.find(nl.gate(g).name); it != cfg.resets.end()) t.pis[i] = !it->second;
    if (g == se) t.pis[i] = cfg.se_active_high ? 0 : 1;
    if (is_clock[g]) t.pis[i] = 0;
  }
  for (const auto& a : async_flops(nl)) t.cube[pis + a.pos] = a.clear != kNoGate ? 1 : 0;
  for (std::size_t i = 0; i < pis; ++i) t.cube[i] = static_cast<std::int8_t>(t.pis[i]);
  return t;
}

// Good-machine values with the clears and presets acting on `st` until it settles.
std::vector<Word> simulate_settled(const Netlist& nl, const std::vector<Word>& pi, std::vector<Word>& st) {
  const auto af = async_flops(nl);
  for (std::size_t round = 0;; ++round) {
    auto v = simulate(nl, pi, st);
    bool changed = false;
    for (const auto& a : af) {
      Word x = st[a.pos];
      if (a.preset != kNoGate) x |= v[a.preset];
      if (a.clear != kNoGate) x &= ~v[a.clear];
      if (x != st[a.pos]) st[a.pos] = x, changed = true;
    }
    if (!changed) return v;
    if (round > nl.flops().size()) throw std::runtime_error("asynchronous set/reset does not settle");
  }
}

}  // namespace

ScanProgram scan_program(const Netlist& nl, const TraceResult& tr, const std::vector<TestCube>& patterns,
                         const StilConfig& cfg) {
  if (!tr.broken.empty()) throw std::runtime_error("scan chain at '" + tr.broken.front() + "' is broken");
  if (!tr.off_chain.empty())
    throw std::runtime_error(std::to_string(tr.off_chain.size()) + " flop(s) are on no scan chain, such as " +
                             nl.gate(tr.off_chain.front()).name + "; STIL patterns need full scan");
  if (tr.chains.empty() && !nl.flops().empty()) throw std::runtime_error("no scan chains");
  const std::size_t pis = nl.inputs().size(), nflops = nl.flops().size();
  std::vector<std::size_t> flop_pos(nl.size(), SIZE_MAX);
  for (std::size_t i = 0; i < nflops; ++i) flop_pos[nl.flops()[i]] = i;
  std::vector<std::size_t> input_pos(nl.size(), SIZE_MAX);
  for (std::size_t i = 0; i < pis; ++i) input_pos[nl.inputs()[i]] = i;

  // Clocks.
  std::set<GateId> clock_set;
  for (GateId ff : nl.flops()) {
    bool inv = false;
    const GateId c = clock_input(nl, ff, inv);
    if (c == kNoGate)
      throw std::runtime_error("the clock of " + nl.gate(ff).name + " does not come from an input port");
    if (inv)
      throw std::runtime_error(nl.gate(ff).name + " captures on the falling clock edge; STIL patterns support " +
                               "rising-edge flops only for now");
    clock_set.insert(c);
  }
  const GateId se = nl.find(cfg.se_port);
  if (!nl.flops().empty() && (se == kNoGate || nl.gate(se).type != GateType::Input))
    throw std::runtime_error("scan enable '" + cfg.se_port + "' is not an input");
  std::vector<int> fixed(pis, -1);  // value forced in every cycle, or -1
  for (const auto& [name, v] : cfg.hold) {
    const GateId g = nl.find(name);
    if (g == kNoGate || input_pos[g] == SIZE_MAX) throw std::runtime_error("cannot hold '" + name + "': not an input");
    if (clock_set.count(g)) throw std::runtime_error("cannot hold the clock '" + name + "'");
    fixed[input_pos[g]] = v;
  }
  const int se_off = cfg.se_active_high ? 0 : 1;

  ScanProgram prog;
  for (std::size_t i = 0; i < pis; ++i) {
    const GateId g = nl.inputs()[i];
    // Clocks are in "_pi" too (forced to 0 in capture), as TetraMAX writes them.
    if (clock_set.count(g)) prog.clk_names.push_back(nl.gate(g).name);
    prog.pi_names.push_back(nl.gate(g).name);
  }
  for (const auto& [name, d] : nl.outputs()) prog.po_names.push_back(name);
  std::size_t longest = 0;
  for (const auto& c : tr.chains) longest = std::max(longest, c.cells.size());
  prog.longest = longest;

  StilSummary& sum = prog.summary;
  sum.patterns = patterns.size();
  sum.chains = tr.chains.size();
  sum.longest = longest;
  sum.clocks = prog.clk_names.size();
  sum.tester_cycles = 1;
  std::vector<std::string> unload(tr.chains.size());  // expected scan-out of the previous pattern
  std::string unload_label;                            // the step that left it
  auto load_step = [&](std::string label, std::vector<std::string> si) {
    ScanStep st;
    st.kind = ScanStep::Load;
    st.label = std::move(label);
    st.unloads = unload_label;
    for (std::size_t i = 0; i < tr.chains.size(); ++i)
      st.so.push_back(unload[i].empty() ? std::string(longest, 'X') : unload[i]);
    st.si = std::move(si);
    prog.steps.push_back(std::move(st));
    sum.tester_cycles += longest;
  };
  auto cube_si = [&](const TestCube* cube) {
    std::vector<std::string> r;
    for (const auto& c : tr.chains) {
      const std::size_t n = c.cells.size();
      std::string s(longest, '0');
      if (cube)
        for (std::size_t t = longest - n; t < longest; ++t) {
          const auto& cell = c.cells[longest - 1 - t];
          const std::int8_t v = (*cube)[pis + flop_pos[cell.flop]];
          s[t] = static_cast<char>('0' + ((v == 1) != cell.inverted));
        }
      r.push_back(s);
    }
    return r;
  };
  auto capture_step = [&](const std::vector<Word>& pi, const std::vector<Word>& val, bool pulse) {
    ScanStep st;
    st.kind = ScanStep::Capture;
    st.pulse = pulse;
    for (std::size_t i = 0; i < pis; ++i) st.pi += static_cast<char>('0' + (pi[i] & 1));
    for (const auto& [name, d] : nl.outputs()) st.po += (val[d] & 1) ? 'H' : 'L';
    prog.steps.push_back(std::move(st));
    sum.tester_cycles += pulse ? 2 : 1;
  };

  // test_setup: clocks off, scan enable off, held inputs at their values.
  if (cfg.chain_test && !tr.chains.empty()) {
    // Flush: two loads with no capture; each unload expects the stream back,
    // shifted by the chain length and inverted where the chain inverts.
    for (std::size_t j = 0; j < kFlushLoads; ++j) {
      std::string s(longest, '0');
      for (std::size_t t = 0; t < longest; ++t) s[t] = flush_bit(j, t);
      load_step("chain test " + std::to_string(j + 1), std::vector<std::string>(tr.chains.size(), s));
      for (std::size_t i = 0; i < tr.chains.size(); ++i) {
        const auto& c = tr.chains[i];
        const std::size_t n = c.cells.size();
        // After the load, cell k holds the stream bit shifted in at step L-1-k
        // (inverted by the path to it); it reaches scan-out at unload step n-1-k.
        std::string u(longest, 'X');
        for (std::size_t t = 0; t < n; ++t) {
          const std::size_t k = n - 1 - t;
          const bool in = flush_bit(j, longest - 1 - k) == '1';
          u[t] = (in != c.so_inverted) ? 'H' : 'L';  // scan-in to scan-out parity
        }
        unload[i] = u;
      }
      unload_label = "chain test " + std::to_string(j + 1);
    }
  }
  std::vector<Word> pi(pis), st(nflops);
  if (!cfg.resets.empty() && !tr.chains.empty()) {
    std::vector<char> is_clock(nl.size(), 0);
    for (GateId c : clock_set) is_clock[c] = 1;
    const auto rt = reset_test(nl, cfg, fixed, is_clock, se);
    load_step("reset test", cube_si(&rt.cube));
    for (std::size_t i = 0; i < pis; ++i) pi[i] = rt.pis[i] ? 1 : 0;
    for (std::size_t i = 0; i < nflops; ++i) st[i] = rt.cube[pis + i] ? 1 : 0;
    const auto val = simulate_settled(nl, pi, st);
    capture_step(pi, val, false);
    sum.reset_test = true;
    for (std::size_t i = 0; i < tr.chains.size(); ++i) {
      const auto& c = tr.chains[i];
      const std::size_t n = c.cells.size();
      std::string u(longest, 'X');
      for (std::size_t t = 0; t < n; ++t) {
        const auto& cell = c.cells[n - 1 - t];
        u[t] = ((st[flop_pos[cell.flop]] & 1) != (c.so_inverted != cell.inverted)) ? 'H' : 'L';
      }
      unload[i] = u;
    }
    unload_label = "reset test";
  }
  for (std::size_t k = 0; k < patterns.size(); ++k) {
    const auto& p = patterns[k];
    if (p.size() != pis + nflops) throw std::runtime_error("pattern " + std::to_string(k) + " has the wrong width");
    for (auto v : p)
      if (v < 0) throw std::runtime_error("pattern " + std::to_string(k) + " has an X; fill it first");
    // The values really applied in capture: scan enable off, held inputs, clocks at 0.
    for (std::size_t i = 0; i < pis; ++i) {
      int v = p[i];
      if (fixed[i] >= 0) v = fixed[i];
      if (nl.inputs()[i] == se) v = se_off;
      if (clock_set.count(nl.inputs()[i])) v = 0;
      pi[i] = v ? 1 : 0;
    }
    for (std::size_t i = 0; i < nflops; ++i) st[i] = p[pis + i] ? 1 : 0;
    const auto val = simulate_settled(nl, pi, st);
    load_step("pattern " + std::to_string(k), cube_si(&p));
    capture_step(pi, val, !prog.clk_names.empty());
    for (std::size_t i = 0; i < tr.chains.size(); ++i) {
      const auto& c = tr.chains[i];
      const std::size_t n = c.cells.size();
      std::string s(longest, 'X');
      for (std::size_t t = 0; t < n; ++t) {
        const auto& cell = c.cells[n - 1 - t];
        const bool captured = val[nl.fanins(cell.flop)[0]] & 1;
        s[t] = (captured != (c.so_inverted != cell.inverted)) ? 'H' : 'L';
      }
      unload[i] = s;
    }
    unload_label = "pattern " + std::to_string(k);
  }
  if ((!patterns.empty() || cfg.chain_test || sum.reset_test) && !tr.chains.empty()) load_step("end", cube_si(nullptr));
  return prog;
}

StilSummary write_stil_patterns(std::ostream& out, const Netlist& nl, const TraceResult& tr,
                                const std::vector<TestCube>& patterns, const StilConfig& cfg) {
  const ScanProgram prog = scan_program(nl, tr, patterns, cfg);
  const auto& pi_names = prog.pi_names;
  const auto& clk_names = prog.clk_names;
  const auto& po_names = prog.po_names;
  const std::size_t longest = prog.longest;
  const GateId se = nl.find(cfg.se_port);
  const int se_off = cfg.se_active_high ? 0 : 1;
  std::vector<std::string> si_names, so_names;
  std::set<std::string> si_set, so_set;
  for (const auto& c : tr.chains) {
    si_names.push_back(c.si_port);
    so_names.push_back(c.so_port);
    si_set.insert(c.si_port);
    so_set.insert(c.so_port);
  }
  auto cell_name = [&](GateId f) {
    return f < cfg.cell_names.size() && !cfg.cell_names[f].empty() ? cfg.cell_names[f] : nl.gate(f).name;
  };

  out << "STIL 1.0;\n\n";
  out << "Header {\n  Title " << q(nl.name + " stuck-at patterns") << ";\n  Source \"written by rithereal\";\n";
  out << "  History { Ann {* " << patterns.size() << " patterns, " << tr.chains.size() << " chain(s), longest "
      << longest << " *} }\n}\n\n";
  out << "Signals {\n";
  for (GateId g : nl.inputs())
    out << "  " << q(nl.gate(g).name) << " In" << (si_set.count(nl.gate(g).name) ? " { ScanIn; }" : ";") << "\n";
  for (const auto& n : po_names) out << "  " << q(n) << " Out" << (so_set.count(n) ? " { ScanOut; }" : ";") << "\n";
  out << "}\n\n";
  out << "SignalGroups {\n";
  out << "  \"_pi\" = " << group(pi_names) << ";\n";
  out << "  \"_po\" = " << group(po_names) << ";\n";
  if (!clk_names.empty()) out << "  \"_clk\" = " << group(clk_names) << ";\n";
  if (!si_names.empty()) out << "  \"_si\" = " << group(si_names) << " { ScanIn; }\n";
  if (!so_names.empty()) out << "  \"_so\" = " << group(so_names) << " { ScanOut; }\n";
  out << "}\n\n";
  if (!tr.chains.empty()) {
    out << "ScanStructures {\n";
    for (std::size_t i = 0; i < tr.chains.size(); ++i) {
      const auto& c = tr.chains[i];
      out << "  ScanChain \"chain" << i + 1 << "\" {\n    ScanLength " << c.cells.size() << ";\n";
      out << "    ScanIn " << q(c.si_port) << ";\n    ScanOut " << q(c.so_port) << ";\n";
      out << "    ScanInversion " << (c.so_inverted ? 1 : 0) << ";\n    ScanCells";
      bool inv = false;
      for (const auto& cell : c.cells) {
        out << "\n      " << (cell.inverted != inv ? "! " : "") << q(cell_name(cell.flop));
        inv = cell.inverted;
      }
      out << ";\n";
      bool dummy = false;
      if (!c.cells.empty()) out << "    ScanMasterClock " << q(nl.gate(clock_input(nl, c.cells[0].flop, dummy)).name) << ";\n";
      out << "  }\n";
    }
    out << "}\n\n";
  }
  out << "Timing {\n  WaveformTable \"_default_WFT_\" {\n    Period '" << cfg.period << "';\n    Waveforms {\n";
  // TetraMAX/TestMAX want Z and N on every input and T on every output
  // even when the patterns do not use them.
  out << "      \"_pi\" { 01ZN { '0ns' D/U/Z/N; } }\n";
  if (!clk_names.empty()) {
    out << "      \"_clk\" { 01ZN { '0ns' D/U/Z/N; } }\n";
    out << "      \"_clk\" { P { '0ns' D; '45ns' U; '55ns' D; } }\n";
  }
  out << "      \"_po\" { LHTX { '0ns' X; '40ns' L/H/T/X; } }\n";
  out << "    }\n  }\n}\n\n";
  out << "PatternBurst \"_burst_\" { PatList { \"_pattern_\" { } } }\n";
  out << "PatternExec { PatternBurst \"_burst_\"; }\n\n";

  const std::string clk0(clk_names.size(), '0'), clkP(clk_names.size(), 'P'), poX(po_names.size(), 'X');
  const std::string se_on = std::to_string(1 - se_off);
  // Procedure names follow TetraMAX: "capture_<clock>" with one clock,
  // "multiclock_capture" with several, and "capture" without a pulse.
  const std::string capture_name =
      clk_names.empty() ? "capture" : clk_names.size() == 1 ? "capture_" + clk_names[0] : "multiclock_capture";
  out << "Procedures {\n";
  auto capture_proc = [&](const std::string& name, bool pulse) {
    out << "  " << q(name) << " {\n    W \"_default_WFT_\";\n";
    out << "    C { \"_po\" = " << poX << "; }\n";
    // The clocks are in "_pi", so this also returns them to 0: a waveform stays
    // until it is changed, and the last shift cycle left them at P.
    out << "    \"forcePI_measurePO\": V { \"_pi\" = " << std::string(pi_names.size(), '#') << "; \"_po\" = "
        << std::string(po_names.size(), '#') << "; }\n";
    if (pulse) out << "    C { \"_po\" = " << poX << "; }\n    \"pulse\": V { \"_clk\" = " << clkP << "; }\n";
    out << "  }\n";
  };
  if (!clk_names.empty()) capture_proc(capture_name, true);
  capture_proc("capture", false);
  if (!tr.chains.empty()) {
    out << "  \"load_unload\" {\n    W \"_default_WFT_\";\n";
    // Scan enable on and the asynchronous resets off while shifting.
    out << "    C { " << (clk_names.empty() ? "" : "\"_clk\" = " + clk0 + "; ") << q(cfg.se_port) << " = " << se_on << ";";
    for (const auto& [name, v] : cfg.resets) out << " " << q(name) << " = " << (v ? 1 : 0) << ";";
    out << " \"_po\" = " << poX << "; }\n";
    out << "    Shift { V { \"_si\" = " << std::string(si_names.size(), '#') << "; \"_so\" = "
        << std::string(so_names.size(), '#') << ";" << (clk_names.empty() ? "" : " \"_clk\" = " + clkP + ";")
        << " } }\n  }\n";
  }
  out << "}\n\n";

  // test_setup: clocks off, scan enable off, held inputs at their values.
  out << "MacroDefs {\n  \"test_setup\" {\n    W \"_default_WFT_\";\n    V {";
  if (!clk_names.empty()) out << " \"_clk\" = " << clk0 << ";";
  if (se != kNoGate) out << " " << q(cfg.se_port) << " = " << se_off << ";";
  for (const auto& [name, v] : cfg.hold) out << " " << q(name) << " = " << (v ? 1 : 0) << ";";
  out << " }\n  }\n}\n\n";

  // The applied values and the good-machine responses.
  out << "Pattern \"_pattern_\" {\n  W \"_default_WFT_\";\n";
  out << "  \"precondition all Signals\": C { \"_pi\" = " << std::string(pi_names.size(), '0') << "; \"_po\" = " << poX
      << "; }\n";
  out << "  Macro \"test_setup\";\n";
  for (const auto& step : prog.steps) {
    if (step.kind == ScanStep::Load) {
      out << "  " << q(step.label) << ": Call \"load_unload\" {";
      for (std::size_t i = 0; i < tr.chains.size(); ++i) out << " " << q(tr.chains[i].so_port) << " = " << step.so[i] << ";";
      for (std::size_t i = 0; i < tr.chains.size(); ++i) out << " " << q(tr.chains[i].si_port) << " = " << step.si[i] << ";";
      out << " }\n";
    } else {
      out << "  Call " << q(step.pulse ? capture_name : "capture") << " { \"_pi\" = " << step.pi << "; \"_po\" = " << step.po
          << "; }\n";
    }
  }
  out << "}\n";
  return prog.summary;
}

namespace {

// Three-valued words: bit k of `one` set means lane k is 1, of `zero` means 0,
// neither means X.
struct V3 {
  Word one = 0, zero = 0;
};

V3 v3_not(V3 a) { return {a.zero, a.one}; }
V3 v3_and(V3 a, V3 b) { return {a.one & b.one, a.zero | b.zero}; }
V3 v3_or(V3 a, V3 b) { return {a.one | b.one, a.zero & b.zero}; }
V3 v3_xor(V3 a, V3 b) { return {(a.one & b.zero) | (a.zero & b.one), (a.one & b.one) | (a.zero & b.zero)}; }
V3 v3_const(bool v) { return v ? V3{kAllOnes, 0} : V3{0, kAllOnes}; }
V3 v3_force(V3 a, Word sa0, Word sa1) {  // lanes with a stuck-at value
  return {(a.one & ~sa0) | sa1, (a.zero & ~sa1) | sa0};
}

}  // namespace

std::vector<char> chain_test_detects(const Netlist& nl, const TraceResult& tr, const StilConfig& cfg,
                                     const std::vector<Fault>& faults) {
  std::vector<char> det(faults.size(), 0);
  if (tr.chains.empty()) return det;
  const std::size_t pis = nl.inputs().size(), nflops = nl.flops().size(), N = nl.size();
  const auto af = async_flops(nl);
  std::size_t longest = 0;
  for (const auto& c : tr.chains) longest = std::max(longest, c.cells.size());
  std::vector<std::size_t> input_pos(N, SIZE_MAX);
  for (std::size_t i = 0; i < pis; ++i) input_pos[nl.inputs()[i]] = i;
  const GateId se = nl.find(cfg.se_port);
  if (se == kNoGate || input_pos[se] == SIZE_MAX) throw std::runtime_error("scan enable is not an input");
  // Input values in the flush cycles: 0 (the precondition), held inputs, scan
  // enable on, scan-ins from the stream, clocks 0 for the evaluation.
  std::vector<int> base(pis, 0);
  for (const auto& [name, v] : cfg.hold) {
    const GateId g = nl.find(name);
    if (g != kNoGate && input_pos[g] != SIZE_MAX) base[input_pos[g]] = v;
  }
  base[input_pos[se]] = cfg.se_active_high ? 1 : 0;
  std::vector<std::size_t> si_pos, so_driver;
  for (const auto& c : tr.chains) {
    const GateId g = nl.find(c.si_port);
    si_pos.push_back(input_pos[g]);
    GateId d = kNoGate;
    for (const auto& [name, drv] : nl.outputs())
      if (name == c.so_port) d = drv;
    so_driver.push_back(d);
  }

  for (std::size_t lo = 0; lo < faults.size(); lo += 63) {
    // Lane 63 is the good machine; lanes 0..62 carry one fault each.
    const std::size_t nf = std::min<std::size_t>(63, faults.size() - lo);
    const Word good_lane = Word{1} << 63;
    std::vector<Word> s0(N, 0), s1(N, 0);  // stem faults
    struct PinFault { GateId g; std::uint32_t pin; Word sa0, sa1; };
    std::vector<PinFault> pinf;
    for (std::size_t k = 0; k < nf; ++k) {
      const Fault& f = faults[lo + k];
      const Word m = Word{1} << k;
      if (f.pin < 0) (f.stuck_at_one ? s1 : s0)[f.gate] |= m;
      else pinf.push_back({f.gate, static_cast<std::uint32_t>(f.pin), f.stuck_at_one ? 0 : m, f.stuck_at_one ? m : 0});
    }
    std::vector<std::vector<std::size_t>> pins_of(N);
    for (std::size_t i = 0; i < pinf.size(); ++i) pins_of[pinf[i].g].push_back(i);
    auto pin_value = [&](GateId g, std::size_t i, V3 v) {
      for (std::size_t j : pins_of[g])
        if (pinf[j].pin == i) v = v3_force(v, pinf[j].sa0, pinf[j].sa1);
      return v;
    };
    std::vector<V3> val(N), state(nflops);  // state starts X in every lane
    // step < 0: the scan-ins carry the next pattern's data, taken as X.
    // Asynchronous clears and presets act on the state as soon as they are on.
    auto settle = [&] {
      bool changed = false;
      for (const auto& a : af) {
        V3 x = state[a.pos];
        if (a.preset != kNoGate) x = {x.one | val[a.preset].one, x.zero & val[a.preset].zero};
        if (a.clear != kNoGate) x = {x.one & val[a.clear].zero, x.zero | val[a.clear].one};
        if (x.one != state[a.pos].one || x.zero != state[a.pos].zero) state[a.pos] = x, changed = true;
      }
      return changed;
    };
    auto evaluate = [&](long step) {
      for (std::size_t round = 0; round <= nflops; ++round) {
        for (std::size_t i = 0; i < pis; ++i) val[nl.inputs()[i]] = v3_const(base[i]);
        for (std::size_t c = 0; c < si_pos.size(); ++c)
          val[nl.inputs()[si_pos[c]]] =
              step < 0 ? V3{}
                       : v3_const(flush_bit(static_cast<std::size_t>(step) / longest,
                                            static_cast<std::size_t>(step) % longest) == '1');
        for (std::size_t i = 0; i < nflops; ++i) val[nl.flops()[i]] = state[i];
        for (GateId g : nl.topo_order()) {
          const GateType t = nl.gate(g).type;
          const auto fi = nl.fanins(g);
          auto in = [&](std::size_t i) { return pin_value(g, i, val[fi[i]]); };
          V3 r;
          switch (t) {
            case GateType::Input:
            case GateType::Dff: r = val[g]; break;
            case GateType::Const0: r = v3_const(false); break;
            case GateType::Const1: r = v3_const(true); break;
            case GateType::Buf: r = in(0); break;
            case GateType::Not: r = v3_not(in(0)); break;
            case GateType::And:
            case GateType::Nand:
              r = v3_const(true);
              for (std::size_t i = 0; i < fi.size(); ++i) r = v3_and(r, in(i));
              if (t == GateType::Nand) r = v3_not(r);
              break;
            case GateType::Or:
            case GateType::Nor:
              r = v3_const(false);
              for (std::size_t i = 0; i < fi.size(); ++i) r = v3_or(r, in(i));
              if (t == GateType::Nor) r = v3_not(r);
              break;
            case GateType::Xor:
            case GateType::Xnor:
              r = v3_const(false);
              for (std::size_t i = 0; i < fi.size(); ++i) r = v3_xor(r, in(i));
              if (t == GateType::Xnor) r = v3_not(r);
              break;
            case GateType::Mux2: {
              const V3 s = in(0), a = in(1), b = in(2);
              r = v3_or(v3_or(v3_and(v3_not(s), a), v3_and(s, b)), v3_and(a, b));
              break;
            }
            default: r = {}; break;
          }
          val[g] = v3_force(r, s0[g], s1[g]);
        }
        if (!settle()) break;
      }
    };
    auto clock = [&] {
      for (std::size_t i = 0; i < nflops; ++i) state[i] = pin_value(nl.flops()[i], 0, val[nl.fanins(nl.flops()[i])[0]]);
    };
    Word found = 0;
    // test_setup and the V before each shift do not clock. Load j shifts
    // stream j in while the scan-outs show what load j-1 left (compared for
    // the first n bits of each chain); after the last flush load the next
    // pattern's load shows it, with its own scan-in data taken as X.
    for (std::size_t j = 0; j <= kFlushLoads; ++j) {
      for (std::size_t t = 0; t < longest; ++t) {
        evaluate(j < kFlushLoads ? static_cast<long>(j * longest + t) : -1);
        if (j > 0)
          for (std::size_t c = 0; c < tr.chains.size(); ++c) {
            if (t >= tr.chains[c].cells.size() || so_driver[c] == kNoGate) continue;
            const V3 o = val[so_driver[c]];
            const bool g1 = o.one & good_lane, g0 = o.zero & good_lane;
            if (!g1 && !g0) continue;  // cannot happen for a working chain
            found |= g1 ? o.zero : o.one;  // lanes known to differ from the good machine
          }
        clock();
      }
    }
    for (std::size_t k = 0; k < nf; ++k)
      if (found >> k & 1) det[lo + k] = 1;
  }
  return det;
}

std::vector<char> stil_detects(const Netlist& nl, const TraceResult& tr, const StilConfig& cfg,
                               const std::vector<TestCube>& patterns, const std::vector<Fault>& faults) {
  std::vector<char> det(faults.size(), 0);
  if (tr.chains.empty() || faults.empty()) return det;
  const std::size_t pis = nl.inputs().size(), nflops = nl.flops().size(), N = nl.size();
  const auto af = async_flops(nl);
  std::size_t longest = 0;
  for (const auto& c : tr.chains) longest = std::max(longest, c.cells.size());
  std::vector<std::size_t> input_pos(N, SIZE_MAX), flop_pos(N, SIZE_MAX);
  for (std::size_t i = 0; i < pis; ++i) input_pos[nl.inputs()[i]] = i;
  for (std::size_t i = 0; i < nflops; ++i) flop_pos[nl.flops()[i]] = i;
  const GateId se = nl.find(cfg.se_port);
  if (se == kNoGate || input_pos[se] == SIZE_MAX) throw std::runtime_error("scan enable is not an input");
  const int se_on = cfg.se_active_high ? 1 : 0;
  std::vector<int> fixed(pis, -1);
  for (const auto& [name, v] : cfg.hold) {
    const GateId g = nl.find(name);
    if (g != kNoGate && input_pos[g] != SIZE_MAX) fixed[input_pos[g]] = v;
  }
  std::vector<char> is_clock(N, 0);
  for (GateId ff : nl.flops()) {
    bool inv = false;
    const GateId c = clock_input(nl, ff, inv);
    if (c != kNoGate) is_clock[c] = 1;
  }
  std::vector<std::size_t> si_pos;
  std::vector<GateId> so_driver;
  for (const auto& c : tr.chains) {
    si_pos.push_back(input_pos[nl.find(c.si_port)]);
    GateId d = kNoGate;
    for (const auto& [name, drv] : nl.outputs())
      if (name == c.so_port) d = drv;
    so_driver.push_back(d);
  }
  ResetTest rt;
  std::vector<std::pair<std::size_t, bool>> reset_off;  // input position, value while shifting
  if (!cfg.resets.empty()) {
    rt = reset_test(nl, cfg, fixed, is_clock, se);
    for (const auto& [name, v] : cfg.resets) {
      const GateId g = nl.find(name);
      if (g != kNoGate && input_pos[g] != SIZE_MAX) reset_off.emplace_back(input_pos[g], v);
    }
  }
  // The capture-cycle input values of pattern k, as write_stil_patterns forces them.
  auto capture_pis = [&](const TestCube& p) {
    std::vector<int> v(pis);
    for (std::size_t i = 0; i < pis; ++i) {
      v[i] = p[i] == 1;
      if (fixed[i] >= 0) v[i] = fixed[i];
      if (nl.inputs()[i] == se) v[i] = 1 - se_on;
      if (is_clock[nl.inputs()[i]]) v[i] = 0;
    }
    return v;
  };
  // Scan-in character of chain c at shift t for pattern p (null: the final unload's zeros).
  auto si_bit = [&](std::size_t c, std::size_t t, const TestCube* p) -> int {
    const auto& ch = tr.chains[c];
    const std::size_t n = ch.cells.size();
    if (!p || t < longest - n) return 0;
    const auto& cell = ch.cells[longest - 1 - t];
    return ((*p)[pis + flop_pos[cell.flop]] == 1) != cell.inverted;
  };

  // One simulation of the whole file with lanes[k] in lane k (at most 63; lane
  // 63 is the good machine); returns the lanes some compare tells apart. After
  // the first load, x_flops (if given) gets the flops unknown in a lane that
  // matters (lane 0, or the first 2^|split| lanes); then, with `split` (every
  // lane holds the same fault), the flops in *split that are unknown take every
  // combination of values across the lanes, lane j giving the t-th one bit t
  // of j. Whatever the real state is at that point, one lane has it or a state
  // it covers, the other flops staying unknown.
  constexpr std::size_t kMaxSplit = 5;  // 2^5 lanes, the good machine in lane 63
  // It stops early once every lane in `want` is told apart (want != 0), or at
  // that first load with `to_checkpoint`; x_lanes (if given) gets the lanes with
  // an unknown flop there.
  auto run = [&](const std::vector<Fault>& lanes, const std::vector<std::size_t>* split,
                 std::vector<std::size_t>* x_flops, Word want, bool to_checkpoint, Word* x_lanes) -> Word {
    const std::size_t nf = lanes.size();
    const Word good_lane = Word{1} << 63;
    std::vector<Word> s0(N, 0), s1(N, 0);
    struct PinFault { GateId g; std::uint32_t pin; Word sa0, sa1; };
    std::vector<PinFault> pinf;
    for (std::size_t k = 0; k < nf; ++k) {
      const Fault& f = lanes[k];
      const Word m = Word{1} << k;
      if (f.pin < 0) (f.stuck_at_one ? s1 : s0)[f.gate] |= m;
      else pinf.push_back({f.gate, static_cast<std::uint32_t>(f.pin), f.stuck_at_one ? 0 : m, f.stuck_at_one ? m : 0});
    }
    std::vector<std::vector<std::size_t>> pins_of(N);
    for (std::size_t i = 0; i < pinf.size(); ++i) pins_of[pinf[i].g].push_back(i);
    auto pin_value = [&](GateId g, std::size_t i, V3 v) {
      for (std::size_t j : pins_of[g])
        if (pinf[j].pin == i) v = v3_force(v, pinf[j].sa0, pinf[j].sa1);
      return v;
    };
    std::vector<V3> val(N), state(nflops);  // power-up: X
    std::vector<V3> in(pis);
    const Word used = split ? (Word{1} << (std::size_t{1} << split->size())) - 1 : Word{1};
    // Asynchronous clears and presets act on the state as soon as they are on.
    auto settle = [&] {
      bool changed = false;
      for (const auto& a : af) {
        V3 x = state[a.pos];
        if (a.preset != kNoGate) x = {x.one | val[a.preset].one, x.zero & val[a.preset].zero};
        if (a.clear != kNoGate) x = {x.one & val[a.clear].zero, x.zero | val[a.clear].one};
        if (x.one != state[a.pos].one || x.zero != state[a.pos].zero) state[a.pos] = x, changed = true;
      }
      return changed;
    };
    auto evaluate = [&] {
      for (std::size_t round = 0; round <= nflops; ++round) {
        for (std::size_t i = 0; i < pis; ++i) val[nl.inputs()[i]] = in[i];
        for (std::size_t i = 0; i < nflops; ++i) val[nl.flops()[i]] = state[i];
        for (GateId g : nl.topo_order()) {
          const GateType t = nl.gate(g).type;
          const auto fi = nl.fanins(g);
          auto inp = [&](std::size_t i) { return pin_value(g, i, val[fi[i]]); };
          V3 r;
          switch (t) {
            case GateType::Input:
            case GateType::Dff: r = val[g]; break;
            case GateType::Const0: r = v3_const(false); break;
            case GateType::Const1: r = v3_const(true); break;
            case GateType::Buf: r = inp(0); break;
            case GateType::Not: r = v3_not(inp(0)); break;
            case GateType::And:
            case GateType::Nand:
              r = v3_const(true);
              for (std::size_t i = 0; i < fi.size(); ++i) r = v3_and(r, inp(i));
              if (t == GateType::Nand) r = v3_not(r);
              break;
            case GateType::Or:
            case GateType::Nor:
              r = v3_const(false);
              for (std::size_t i = 0; i < fi.size(); ++i) r = v3_or(r, inp(i));
              if (t == GateType::Nor) r = v3_not(r);
              break;
            case GateType::Xor:
            case GateType::Xnor:
              r = v3_const(false);
              for (std::size_t i = 0; i < fi.size(); ++i) r = v3_xor(r, inp(i));
              if (t == GateType::Xnor) r = v3_not(r);
              break;
            case GateType::Mux2: {
              const V3 sl = inp(0), a = inp(1), b = inp(2);
              r = v3_or(v3_or(v3_and(v3_not(sl), a), v3_and(sl, b)), v3_and(a, b));
              break;
            }
            default: r = {}; break;
          }
          val[g] = v3_force(r, s0[g], s1[g]);
        }
        if (!settle()) break;
      }
    };
    auto clock = [&] {
      for (std::size_t i = 0; i < nflops; ++i) state[i] = pin_value(nl.flops()[i], 0, val[nl.fanins(nl.flops()[i])[0]]);
    };
    Word found = 0;
    bool stop = false;
    auto compare = [&](GateId d) {
      const V3 o = val[d];
      const bool g1 = o.one & good_lane, g0 = o.zero & good_lane;
      if (g1 || g0) found |= g1 ? o.zero : o.one;
      if (want && (found & want) == want) stop = true;
    };
    // Inputs as the tester holds them: precondition 0, test_setup's held values.
    std::vector<int> cur(pis, 0);
    for (std::size_t i = 0; i < pis; ++i)
      if (fixed[i] >= 0) cur[i] = fixed[i];
    // One load_unload: scan enable on, scan-ins from `bit`, compare the first n
    // scan-out bits of each chain when the previous load or capture left known data.
    bool checked = false;
    auto checkpoint = [&] {
      if (x_lanes) {
        *x_lanes = 0;
        for (std::size_t i = 0; i < nflops; ++i) *x_lanes |= ~(state[i].one | state[i].zero) & ~good_lane;
      }
      if (to_checkpoint) stop = true;
      if (x_flops)
        for (std::size_t i = 0; i < nflops; ++i)
          if (~(state[i].one | state[i].zero) & used) x_flops->push_back(i);
      if (split)
        for (std::size_t t = 0; t < split->size(); ++t) {
          Word ones = 0;
          for (std::size_t j = 0; j < 63; ++j) ones |= static_cast<Word>((j >> t) & 1) << j;
          V3& st = state[(*split)[t]];
          // Lanes where the flop is known keep their value; the good machine is untouched.
          const Word x = ~(st.one | st.zero) & ~good_lane;
          st = {st.one | (ones & x), st.zero | (~ones & x)};
        }
    };
    auto load = [&](bool compare_out, auto&& bit) {
      for (std::size_t t = 0; t < longest && !stop; ++t) {
        for (std::size_t i = 0; i < pis; ++i) in[i] = v3_const(cur[i]);
        in[input_pos[se]] = v3_const(se_on);
        for (const auto& [i, v] : reset_off) in[i] = v3_const(v);
        for (std::size_t c = 0; c < si_pos.size(); ++c) in[si_pos[c]] = v3_const(bit(c, t));
        evaluate();
        if (compare_out)
          for (std::size_t c = 0; c < tr.chains.size(); ++c)
            if (t < tr.chains[c].cells.size() && so_driver[c] != kNoGate) compare(so_driver[c]);
        clock();
      }
      if (!checked && !stop) {
        checked = true;
        checkpoint();
      }
    };
    bool have = false;  // the chains hold known data to unload
    if (cfg.chain_test)
      for (std::size_t j = 0; j < kFlushLoads; ++j) {
        load(have, [&](std::size_t, std::size_t t) { return flush_bit(j, t) == '1'; });
        have = true;
      }
    if (!cfg.resets.empty() && !stop) {  // the reset test: load, resets on with no clock, compare outputs
      load(have, [&](std::size_t c, std::size_t t) { return si_bit(c, t, &rt.cube); });
      cur = rt.pis;
      for (std::size_t i = 0; i < pis; ++i) in[i] = v3_const(cur[i]);
      evaluate();
      for (const auto& [name, d] : nl.outputs()) compare(d);
      have = true;
    }
    for (const auto& p : patterns) {
      if (stop) return found;
      load(have, [&](std::size_t c, std::size_t t) { return si_bit(c, t, &p); });
      cur = capture_pis(p);
      for (std::size_t i = 0; i < pis; ++i) in[i] = v3_const(cur[i]);
      evaluate();
      for (const auto& [name, d] : nl.outputs()) compare(d);
      clock();
      have = true;
    }
    if (have && !stop) load(true, [&](std::size_t c, std::size_t t) { return si_bit(c, t, nullptr); });
    return found;
  };

  // Faults left undetected with flops still unknown after the first load: three-valued
  // logic cannot see a fault that traps an unknown power-up value (a cell that
  // holds its value while shifting, say), since each value may show, but not
  // at the same compare. Each such fault is simulated again with a few of
  // those flops split into every combination of values right after the first
  // load (the rest unknown); it is detected if every combination is. The flops
  // to split are added one at a time: each time, the unknown flop nearest its
  // scan-in, where the unknown values enter the chain.
  std::vector<std::size_t> chain_pos(nflops, SIZE_MAX);
  for (const auto& c : tr.chains)
    for (std::size_t k = 0; k < c.cells.size(); ++k) chain_pos[flop_pos[c.cells[k].flop]] = k;
  std::vector<std::size_t> retry;
  for (std::size_t lo = 0; lo < faults.size(); lo += 63) {
    const std::size_t nf = std::min<std::size_t>(63, faults.size() - lo);
    const std::vector<Fault> lanes(faults.begin() + static_cast<std::ptrdiff_t>(lo),
                                   faults.begin() + static_cast<std::ptrdiff_t>(lo + nf));
    Word x_lanes = 0;
    const Word found = run(lanes, nullptr, nullptr, 0, false, &x_lanes);
    for (std::size_t k = 0; k < nf; ++k)
      if (found >> k & 1) det[lo + k] = 1;
      else if (x_lanes >> k & 1) retry.push_back(lo + k);
  }
  constexpr std::size_t kMaxRetries = 256;  // bounds the run time on large designs
  if (retry.size() > kMaxRetries) retry.resize(kMaxRetries);
  for (std::size_t i : retry) {
    const std::vector<Fault> lanes(63, faults[i]);
    std::vector<std::size_t> split, unknown;
    double last_share = 0;
    run(lanes, &split, &unknown, 0, true, nullptr);  // no split yet: what is unknown after the first load
    while (split.size() < kMaxSplit) {
      std::size_t pick = SIZE_MAX;
      for (std::size_t f : unknown)
        if (std::find(split.begin(), split.end(), f) == split.end() &&
            (pick == SIZE_MAX || chain_pos[f] < chain_pos[pick]))
          pick = f;
      if (pick == SIZE_MAX) break;
      split.push_back(pick);
      unknown.clear();
      const Word all = (Word{1} << (std::size_t{1} << split.size())) - 1;
      const Word got = run(lanes, &split, &unknown, all, false, nullptr) & all;
      if (got == all) {
        det[i] = 1;
        break;
      }
      // Give up unless more of the combinations are told apart than before.
      const double share = static_cast<double>(std::popcount(got)) / static_cast<double>(std::popcount(all));
      if (share <= last_share) break;
      last_share = share;
    }
  }
  return det;
}

}  // namespace rith
