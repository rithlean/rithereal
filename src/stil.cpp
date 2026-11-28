// SPDX-License-Identifier: Apache-2.0
#include "rith/stil.hpp"

#include <algorithm>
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

}  // namespace

StilSummary write_stil_patterns(std::ostream& out, const Netlist& nl, const TraceResult& tr,
                                const std::vector<TestCube>& patterns, const StilConfig& cfg) {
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

  std::vector<std::string> pi_names, clk_names, po_names, si_names, so_names;
  std::vector<std::size_t> pi_index;  // positions in nl.inputs() of the "_pi" signals
  for (std::size_t i = 0; i < pis; ++i) {
    const GateId g = nl.inputs()[i];
    if (clock_set.count(g)) {
      clk_names.push_back(nl.gate(g).name);
    } else {
      pi_names.push_back(nl.gate(g).name);
      pi_index.push_back(i);
    }
  }
  for (const auto& [name, d] : nl.outputs()) po_names.push_back(name);
  std::set<std::string> si_set, so_set;
  std::size_t longest = 0;
  for (const auto& c : tr.chains) {
    si_names.push_back(c.si_port);
    so_names.push_back(c.so_port);
    si_set.insert(c.si_port);
    so_set.insert(c.so_port);
    longest = std::max(longest, c.cells.size());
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
  out << "      \"_pi\" { 01 { '0ns' D/U; } }\n";
  if (!clk_names.empty()) {
    out << "      \"_clk\" { 01 { '0ns' D/U; } }\n";
    out << "      \"_clk\" { P { '0ns' D; '45ns' U; '55ns' D; } }\n";
  }
  out << "      \"_po\" { LHX { '0ns' X; '40ns' L/H/X; } }\n";
  out << "    }\n  }\n}\n\n";
  out << "PatternBurst \"_burst_\" { PatList { \"_pattern_\" { } } }\n";
  out << "PatternExec { PatternBurst \"_burst_\"; }\n\n";

  const std::string clk0(clk_names.size(), '0'), clkP(clk_names.size(), 'P'), poX(po_names.size(), 'X');
  const std::string se_on = std::to_string(1 - se_off);
  out << "Procedures {\n";
  out << "  \"capture\" {\n    W \"_default_WFT_\";\n";
  // Clocks are set to 0 here: a waveform stays until it is changed, and the
  // last shift cycle left them at P.
  out << "    V { \"_pi\" = " << std::string(pi_names.size(), '#') << "; \"_po\" = " << std::string(po_names.size(), '#')
      << ";" << (clk_names.empty() ? "" : " \"_clk\" = " + clk0 + ";") << " }\n";
  if (!clk_names.empty()) out << "    V { \"_po\" = " << poX << "; \"_clk\" = " << clkP << "; }\n";
  out << "  }\n";
  if (!tr.chains.empty()) {
    out << "  \"load_unload\" {\n    W \"_default_WFT_\";\n";
    out << "    C { " << (clk_names.empty() ? "" : "\"_clk\" = " + clk0 + "; ") << "\"_po\" = " << poX << "; }\n";
    out << "    V { " << q(cfg.se_port) << " = " << se_on << "; }\n";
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
  StilSummary sum;
  sum.patterns = patterns.size();
  sum.chains = tr.chains.size();
  sum.longest = longest;
  sum.clocks = clk_names.size();
  sum.tester_cycles = 1;
  std::vector<std::string> unload(tr.chains.size());  // expected scan-out of the previous pattern
  auto load_unload = [&](const TestCube* cube) {
    out << "  Call \"load_unload\" {";
    for (std::size_t i = 0; i < tr.chains.size(); ++i) {
      const auto& c = tr.chains[i];
      out << " " << q(c.so_port) << " = " << (unload[i].empty() ? std::string(longest, 'X') : unload[i]) << ";";
    }
    for (std::size_t i = 0; i < tr.chains.size(); ++i) {
      const auto& c = tr.chains[i];
      const std::size_t n = c.cells.size();
      std::string s(longest, '0');
      if (cube)
        for (std::size_t t = longest - n; t < longest; ++t) {
          const auto& cell = c.cells[longest - 1 - t];
          const std::int8_t v = (*cube)[pis + flop_pos[cell.flop]];
          s[t] = static_cast<char>('0' + ((v == 1) != cell.inverted));
        }
      out << " " << q(c.si_port) << " = " << s << ";";
    }
    out << " }\n";
    sum.tester_cycles += longest + 1;
  };
  out << "Pattern \"_pattern_\" {\n  W \"_default_WFT_\";\n";
  out << "  \"precondition all Signals\": C { \"_pi\" = " << std::string(pi_names.size(), '0') << "; \"_po\" = " << poX
      << "; }\n";
  out << "  Macro \"test_setup\";\n";
  std::vector<Word> pi(pis), st(nflops);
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
    const auto val = simulate(nl, pi, st);
    out << "  \"pattern " << k << "\": ";
    load_unload(&p);
    std::string piv, pov;
    for (std::size_t i : pi_index) piv += static_cast<char>('0' + (pi[i] & 1));
    for (const auto& [name, d] : nl.outputs()) pov += (val[d] & 1) ? 'H' : 'L';
    out << "  Call \"capture\" { \"_pi\" = " << piv << "; \"_po\" = " << pov << "; }\n";
    sum.tester_cycles += clk_names.empty() ? 1 : 2;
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
  }
  if (!patterns.empty() && !tr.chains.empty()) {
    out << "  \"end\": ";
    load_unload(nullptr);
  }
  out << "}\n";
  return sum;
}

}  // namespace rith
