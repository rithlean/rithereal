// SPDX-License-Identifier: Apache-2.0
#include "rith/testbench.hpp"

#include <algorithm>
#include <map>
#include <ostream>
#include <stdexcept>

#include "rith/io.hpp"

namespace rith {
namespace {

// A Verilog string literal.
std::string vstr(const std::string& s) {
  std::string r = "\"";
  for (char c : s) {
    if (c == '"' || c == '\\') r += '\\';
    r += c;
  }
  return r + "\"";
}

// A sized binary literal from STIL characters: the first character is the
// most significant bit. H/1 -> 1, L/0 -> 0, X -> x (not compared).
std::string vbits(const std::string& s) {
  std::string r = std::to_string(s.size()) + "'b";
  for (char c : s) r += c == 'H' || c == '1' ? '1' : c == 'L' || c == '0' ? '0' : 'x';
  return r;
}

}  // namespace

StilSummary write_verilog_testbench(std::ostream& out, const Netlist& nl, const TraceResult& tr,
                                    const std::vector<TestCube>& patterns, const StilConfig& cfg,
                                    const TestbenchConfig& tbc) {
  const ScanProgram prog = scan_program(nl, tr, patterns, cfg);
  if (tr.chains.empty()) throw std::runtime_error("the testbench needs scan chains");
  const std::size_t npi = prog.pi_names.size(), npo = prog.po_names.size(), nch = tr.chains.size();
  const std::size_t L = prog.longest;
  const std::string dut = tbc.module.empty() ? nl.name : tbc.module;
  const std::string tb = tbc.tb_module.empty() ? dut + "_rith_tb" : tbc.tb_module;

  std::map<std::string, std::size_t> pi_index, po_index;
  for (std::size_t i = 0; i < npi; ++i) pi_index[prog.pi_names[i]] = i;
  for (std::size_t k = 0; k < npo; ++k) po_index[prog.po_names[k]] = k;
  // Character i of a STIL string is bit W-1-i of the vector.
  auto pi_bit = [&](const std::string& name) {
    const auto it = pi_index.find(name);
    if (it == pi_index.end()) throw std::runtime_error("'" + name + "' is not an input");
    return "rith_pi[" + std::to_string(npi - 1 - it->second) + "]";
  };
  auto po_bit = [&](const std::string& name) {
    const auto it = po_index.find(name);
    if (it == po_index.end()) throw std::runtime_error("'" + name + "' is not an output");
    return "rith_po[" + std::to_string(npo - 1 - it->second) + "]";
  };
  auto cell_name = [&](GateId f) {
    return f < cfg.cell_names.size() && !cfg.cell_names[f].empty() ? cfg.cell_names[f] : nl.gate(f).name;
  };

  // Port connections.
  std::vector<std::string> conns;
  std::size_t unconnected = 0;
  {
    std::vector<char> pi_used(npi, 0), po_used(npo, 0);
    if (tbc.ports.empty()) {
      for (std::size_t i = 0; i < npi; ++i)
        conns.push_back("." + verilog_identifier(prog.pi_names[i]) + "(" + pi_bit(prog.pi_names[i]) + ")"), pi_used[i] = 1;
      for (std::size_t k = 0; k < npo; ++k)
        conns.push_back("." + verilog_identifier(prog.po_names[k]) + "(" + po_bit(prog.po_names[k]) + ")"), po_used[k] = 1;
    } else {
      for (const auto& p : tbc.ports) {
        std::vector<std::string> bits;
        if (!p.vector) {
          bits.push_back(p.name);
        } else {
          const long step = p.msb >= p.lsb ? -1 : 1;
          for (long i = p.msb;; i += step) {
            bits.push_back(p.name + "[" + std::to_string(i) + "]");
            if (i == p.lsb) break;
          }
        }
        std::string expr;
        for (const auto& b : bits) {
          std::string e;
          if (p.input) {
            const auto it = pi_index.find(b);
            if (it != pi_index.end()) e = pi_bit(b), pi_used[it->second] = 1;
            else e = "1'b0";
          } else {
            const auto it = po_index.find(b);
            if (it != po_index.end()) e = po_bit(b), po_used[it->second] = 1;
            else e = "rith_nc[" + std::to_string(unconnected++) + "]";
          }
          expr += (expr.empty() ? "" : ", ") + e;
        }
        conns.push_back("." + verilog_identifier(p.name) + "(" + (bits.size() > 1 ? "{" + expr + "}" : expr) + ")");
      }
    }
    for (std::size_t i = 0; i < npi; ++i)
      if (!pi_used[i]) throw std::runtime_error("input '" + prog.pi_names[i] + "' is not a port of module " + dut);
    for (std::size_t k = 0; k < npo; ++k)
      if (!po_used[k]) throw std::runtime_error("output '" + prog.po_names[k] + "' is not a port of module " + dut);
  }

  const auto& sum = prog.summary;
  out << "// written by rithereal: Verilog testbench for module " << dut << "\n";
  out << "// " << sum.patterns << " patterns, " << nch << " chain(s), longest " << L << ", " << sum.tester_cycles
      << " tester cycles (" << (cfg.chain_test ? "chain test" : "no chain test")
      << (sum.reset_test ? " + reset test" : "") << ")\n";
  out << "//\n";
  out << "// Applies the same cycles as the STIL file written with it and compares every\n";
  out << "// scan-out and output strobe. Simulate it with the netlist and the cell models:\n";
  out << "//   iverilog -o tb.vvp THIS_FILE.v NETLIST.v CELLS.v && vvp tb.vvp\n";
  out << "//   vcs -full64 THIS_FILE.v NETLIST.v -v CELLS.v -R\n";
  out << "// Plusargs: +chain_only (stop after the chain test), +max_errors=N, +vcd.\n";
  out << "`timescale 1ns/1ps\n\n";
  out << "module " << verilog_identifier(tb) << ";\n";
  out << "  localparam NPI = " << npi << ", NPO = " << npo << ", NCH = " << nch << ", L = " << L << ";\n";
  out << "  localparam PERIOD = 100, STROBE = 40, CLK_RISE = 45, CLK_FALL = 55;\n\n";
  out << "  reg  [NPI-1:0] rith_pi;  // every input, first in STIL \"_pi\" order = most significant\n";
  out << "  wire [NPO-1:0] rith_po;  // every output, in STIL \"_po\" order\n";
  if (unconnected) out << "  wire [" << unconnected - 1 << ":0] rith_nc;  // module outputs rith does not test\n";
  out << "\n  " << verilog_identifier(dut) << " dut (";
  for (std::size_t i = 0; i < conns.size(); ++i) out << (i ? "," : "") << "\n    " << conns[i];
  out << "\n  );\n\n";
  out << "  wire [NCH-1:0] rith_so = {";
  for (std::size_t c = 0; c < nch; ++c) out << (c ? ", " : "") << po_bit(tr.chains[c].so_port);
  out << "};\n";
  out << "  reg [L-1:0] si_d [0:NCH-1];  // scan-in data, bit L-1 shifted first\n";
  out << "  reg [L-1:0] so_d [0:NCH-1];  // expected scan-out, bit L-1 first; x = not compared\n";
  out << "  integer errors, chain_errors, compares, max_errors, t, c, k;\n";
  out << "  reg [NCH-1:0] si_v;\n";
  out << "  reg [8*32:1] step, unloading;\n";
  out << "  reg chain_unload;\n\n";

  // Names for messages.
  std::size_t w = 1;
  for (const auto& n : prog.po_names) w = std::max(w, n.size());
  out << "  function [8*" << w << ":1] po_name(input integer i);\n    case (i)\n";
  for (std::size_t k = 0; k < npo; ++k) out << "      " << k << ": po_name = " << vstr(prog.po_names[k]) << ";\n";
  out << "      default: po_name = \"?\";\n    endcase\n  endfunction\n";
  w = 1;
  for (const auto& ch : tr.chains)
    for (const auto& cell : ch.cells) w = std::max(w, cell_name(cell.flop).size());
  out << "  // Cell t of chain c counted from scan-out (0 = the cell next to scan-out).\n";
  out << "  function [8*" << w << ":1] cell_name(input integer c, input integer t);\n    case (c * L + t)\n";
  for (std::size_t c = 0; c < nch; ++c) {
    const auto& ch = tr.chains[c];
    const std::size_t n = ch.cells.size();
    for (std::size_t t = 0; t < n; ++t)
      out << "      " << c * L + t << ": cell_name = " << vstr(cell_name(ch.cells[n - 1 - t].flop)) << ";\n";
  }
  out << "      default: cell_name = \"?\";\n    endcase\n  endfunction\n";
  w = 1;
  for (const auto& ch : tr.chains) w = std::max(w, ch.si_port.size() + ch.so_port.size() + 4);
  out << "  function [8*" << w << ":1] chain_name(input integer c);\n    case (c)\n";
  for (std::size_t c = 0; c < nch; ++c)
    out << "      " << c << ": chain_name = " << vstr(tr.chains[c].si_port + " -> " + tr.chains[c].so_port) << ";\n";
  out << "      default: chain_name = \"?\";\n    endcase\n  endfunction\n\n";

  // Procedures.
  out << "  task set_clocks(input v);\n    begin\n";
  for (const auto& n : prog.clk_names) out << "      " << pi_bit(n) << " = v;\n";
  out << "    end\n  endtask\n\n";
  out << "  task set_si(input [NCH-1:0] v);\n    begin\n";
  for (std::size_t c = 0; c < nch; ++c) out << "      " << pi_bit(tr.chains[c].si_port) << " = v[" << nch - 1 - c << "];\n";
  out << "    end\n  endtask\n\n";
  out << "  // load_unload: scan enable on, resets off, clocks pulse once per shift;\n";
  out << "  // the other inputs keep their last values, as on a tester.\n";
  out << "  task load_unload;\n    begin\n      set_clocks(0);\n";
  out << "      " << pi_bit(cfg.se_port) << " = 1'b" << (cfg.se_active_high ? 1 : 0) << ";\n";
  for (const auto& [name, v] : cfg.resets) out << "      " << pi_bit(name) << " = 1'b" << (v ? 1 : 0) << ";\n";
  out << "      for (t = 0; t < L; t = t + 1) begin\n";
  out << "        for (c = 0; c < NCH; c = c + 1) si_v[NCH-1-c] = si_d[c][L-1-t];\n";
  out << "        set_si(si_v);\n";
  out << "        #(STROBE);\n";
  out << "        for (c = 0; c < NCH; c = c + 1)\n";
  out << "          if (so_d[c][L-1-t] !== 1'bx) begin\n";
  out << "            compares = compares + 1;\n";
  out << "            if (rith_so[NCH-1-c] !== so_d[c][L-1-t]) begin\n";
  out << "              errors = errors + 1;\n";
  out << "              if (chain_unload) chain_errors = chain_errors + 1;\n";
  out << "              if (errors <= max_errors)\n";
  out << "                $display(\"MISMATCH %0s: unloading %0s, chain %0d (%0s) shift %0d, cell %0s: expected %b, got %b (%0d ns)\",\n";
  out << "                         step, unloading, c + 1, chain_name(c), t, cell_name(c, t), so_d[c][L-1-t],\n";
  out << "                         rith_so[NCH-1-c], $time);\n";
  out << "            end\n";
  out << "          end\n";
  out << "        #(CLK_RISE - STROBE) set_clocks(1);\n";
  out << "        #(CLK_FALL - CLK_RISE) set_clocks(0);\n";
  out << "        #(PERIOD - CLK_FALL);\n";
  out << "      end\n    end\n  endtask\n\n";
  out << "  // capture: force every input and strobe every output, then (pulse = 1)\n";
  out << "  // one cycle with the clocks pulsed and nothing else changed.\n";
  out << "  task capture(input [NPI-1:0] v, input [NPO-1:0] expect_po, input pulse);\n    begin\n";
  out << "      rith_pi = v;\n      #(STROBE);\n";
  out << "      for (k = 0; k < NPO; k = k + 1) begin\n";
  out << "        compares = compares + 1;\n";
  out << "        if (rith_po[NPO-1-k] !== expect_po[NPO-1-k]) begin\n";
  out << "          errors = errors + 1;\n";
  out << "          if (errors <= max_errors)\n";
  out << "            $display(\"MISMATCH %0s: output %0s: expected %b, got %b (%0d ns)\", step, po_name(k),\n";
  out << "                     expect_po[NPO-1-k], rith_po[NPO-1-k], $time);\n";
  out << "        end\n      end\n";
  out << "      #(PERIOD - STROBE);\n";
  out << "      if (pulse) begin\n";
  out << "        #(CLK_RISE) set_clocks(1);\n        #(CLK_FALL - CLK_RISE) set_clocks(0);\n        #(PERIOD - CLK_FALL);\n";
  out << "      end\n    end\n  endtask\n\n";
  out << "  task rith_finish;\n    begin\n";
  out << "      $display(\"rith testbench: %0d compares, %0d mismatches (%0d in the chain test)\", compares, errors, chain_errors);\n";
  out << "      if (errors == 0) $display(\"PASS\");\n      else $display(\"FAIL\");\n";
  out << "      $finish;\n    end\n  endtask\n\n";

  // The program.
  out << "  initial begin\n";
  out << "    errors = 0; chain_errors = 0; compares = 0; max_errors = 20; chain_unload = 0;\n";
  out << "    if ($value$plusargs(\"max_errors=%d\", max_errors)) ;\n";
  out << "    if ($test$plusargs(\"vcd\")) begin\n      $dumpfile(" << vstr(tb + ".vcd") << ");\n      $dumpvars(0, "
      << verilog_identifier(tb) << ");\n    end\n";
  out << "    // test_setup: every input 0, then clocks off, scan enable off, held inputs.\n";
  out << "    rith_pi = {NPI{1'b0}};\n    set_clocks(0);\n";
  out << "    " << pi_bit(cfg.se_port) << " = 1'b" << (cfg.se_active_high ? 0 : 1) << ";\n";
  for (const auto& [name, v] : cfg.hold) out << "    " << pi_bit(name) << " = 1'b" << (v ? 1 : 0) << ";\n";
  out << "    #(PERIOD);\n";
  const std::string last_chain_test = cfg.chain_test ? "chain test 2" : "";
  for (const auto& st : prog.steps) {
    if (st.kind == ScanStep::Load) {
      const bool chain = st.unloads.rfind("chain test", 0) == 0;
      out << "    step = " << vstr(st.label) << "; unloading = " << vstr(st.unloads.empty() ? "nothing" : st.unloads)
          << "; chain_unload = " << (chain ? 1 : 0) << ";\n";
      for (std::size_t c = 0; c < nch; ++c)
        out << "    si_d[" << c << "] = " << vbits(st.si[c]) << ";\n    so_d[" << c << "] = " << vbits(st.so[c]) << ";\n";
      out << "    load_unload;\n";
      if (!last_chain_test.empty() && st.unloads == last_chain_test) {
        out << "    $display(\"chain test: %0s (%0d mismatches)\", chain_errors ? \"FAIL\" : \"pass\", chain_errors);\n";
        out << "    if ($test$plusargs(\"chain_only\")) rith_finish;\n";
      }
    } else {
      out << "    capture(" << vbits(st.pi) << ", " << vbits(st.po) << ", " << (st.pulse ? 1 : 0) << ");\n";
    }
  }
  out << "    rith_finish;\n  end\nendmodule\n";
  return sum;
}

}  // namespace rith
