// SPDX-License-Identifier: Apache-2.0
#include <cctype>
#include <functional>
#include <istream>
#include <iterator>
#include <map>
#include <ostream>
#include <set>
#include <sstream>
#include <string>
#include <unordered_set>
#include <vector>

#include "rith/design.hpp"
#include "rith/io.hpp"

namespace rith {

namespace {

const std::unordered_set<std::string> kKeywords = {
    "always", "and", "assign", "begin", "buf", "case", "default", "else", "end", "endcase",
    "endmodule", "for", "function", "if", "initial", "inout", "input", "integer", "module",
    "nand", "negedge", "nor", "not", "or", "output", "parameter", "posedge", "reg", "supply0",
    "supply1", "task", "tri", "wire", "xnor", "xor", "logic", "generate", "localparam"};

}  // namespace

std::string verilog_identifier(std::string_view name) {
  bool simple = !name.empty() && (std::isalpha(static_cast<unsigned char>(name[0])) || name[0] == '_');
  for (char c : name)
    if (!(std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '$')) simple = false;
  if (simple && !kKeywords.count(std::string(name))) return std::string(name);
  return "\\" + std::string(name) + " ";
}

Netlist read_verilog(std::istream& in, const std::string& filename, const Library* lib) {
  return elaborate(read_verilog_design(in, filename), lib, filename).netlist;
}

// ---------------------------------------------------------------------------
// Writer
// ---------------------------------------------------------------------------
void write_verilog(std::ostream& out, const Netlist& nl) {
  const auto id = [&](GateId g) { return verilog_identifier(nl.gate(g).name); };

  // Output port names. A .bench output may also be an input (c2670 lists
  // INPUT(143) and OUTPUT(143)); Verilog cannot have one port in both
  // directions, so such an output becomes the port "<name>_out".
  std::set<std::string> output_names;
  std::vector<std::string> out_port;
  std::vector<std::string> renamed;
  std::set<std::string> all_outputs;
  for (const auto& o : nl.outputs()) all_outputs.insert(o.first);
  for (const auto& [name, d] : nl.outputs()) {
    std::string p = name;
    if (nl.find(name) != kNoGate && nl.gate(nl.find(name)).type == GateType::Input) {
      p = name + "_out";
      while (nl.find(p) != kNoGate || output_names.count(p) || all_outputs.count(p)) p += "_";
      renamed.push_back(name + " -> " + p);
    }
    output_names.insert(p);
    out_port.push_back(p);
  }
  bool need_clk = false, uses_dff = false, uses_dffn = false, uses_mux = false;
  bool uses_dffrs = false, uses_dffnrs = false;
  auto is_async = [&](GateId f) { return nl.gate(f).async_clear != kNoGate || nl.gate(f).async_preset != kNoGate; };
  for (GateId f : nl.flops()) {
    if (is_async(f)) (nl.gate(f).falling_edge ? uses_dffnrs : uses_dffrs) = true;
    else (nl.gate(f).falling_edge ? uses_dffn : uses_dff) = true;
    if (nl.gate(f).clock == kNoGate) need_clk = true;
  }
  uses_mux = nl.count(GateType::Mux2) > 0;
  const std::string clk = "rith_clk";
  if (need_clk && nl.find(clk) != kNoGate) throw NetlistError("net name 'rith_clk' is reserved");

  out << "// written by rithereal\n";
  for (const auto& r : renamed) out << "// output that is also an input, renamed: " << r << "\n";
  out << "module " << verilog_identifier(nl.name) << " (";
  bool first = true;
  auto port = [&](const std::string& n) { out << (first ? "" : ",") << "\n    " << n; first = false; };
  if (need_clk) port(clk);
  for (GateId g : nl.inputs()) port(id(g));
  for (const auto& p : out_port) port(verilog_identifier(p));
  out << "\n);\n";

  if (need_clk) out << "  input " << clk << ";\n";
  for (GateId g : nl.inputs()) out << "  input " << id(g) << ";\n";
  for (const auto& p : out_port) out << "  output " << verilog_identifier(p) << ";\n";
  for (GateId g : nl.definition_order())
    if (nl.gate(g).type != GateType::Input && !output_names.count(nl.gate(g).name))
      out << "  wire " << id(g) << ";\n";
  out << "\n";

  std::size_t inst_no = 0;
  for (GateId g : nl.definition_order()) {
    const Gate& gate = nl.gate(g);
    const auto fi = nl.fanins(g);
    if (gate.type == GateType::Input) continue;
    const std::string inst = "rith_i" + std::to_string(inst_no++);
    switch (gate.type) {
      case GateType::Input: break;
      case GateType::Const0: out << "  assign " << id(g) << " = 1'b0;\n"; break;
      case GateType::Const1: out << "  assign " << id(g) << " = 1'b1;\n"; break;
      case GateType::Mux2:
        out << "  rith_mux2 " << inst << " (.S(" << id(fi[0]) << "), .A(" << id(fi[1]) << "), .B("
            << id(fi[2]) << "), .Y(" << id(g) << "));\n";
        break;
      case GateType::Dff:
        if (is_async(g)) {  // D already holds clear ? 0 : preset ? 1 : D, which the model agrees with
          auto ctl = [&](GateId c) { return c == kNoGate ? std::string("1'b0") : id(c); };
          out << (gate.falling_edge ? "  rith_dffnrs " : "  rith_dffrs ") << inst << " (.C("
              << (gate.clock == kNoGate ? clk : id(gate.clock)) << "), .D(" << id(fi[0]) << "), .R("
              << ctl(gate.async_clear) << "), .S(" << ctl(gate.async_preset) << "), .Q(" << id(g) << "));\n";
          break;
        }
        out << (gate.falling_edge ? "  rith_dffn " : "  rith_dff ") << inst << " (.C(" << (gate.clock == kNoGate ? clk : id(gate.clock))
            << "), .D(" << id(fi[0]) << "), .Q(" << id(g) << "));\n";
        break;
      default: {
        std::string prim(to_string(gate.type));
        for (auto& c : prim) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        out << "  " << prim << " " << inst << " (" << id(g);
        for (GateId f : fi) out << ", " << id(f);
        out << ");\n";
      }
    }
  }
  std::size_t k = 0;
  for (const auto& [name, d] : nl.outputs()) {
    const std::string& p = out_port[k++];
    if (p != nl.gate(d).name) out << "  assign " << verilog_identifier(p) << " = " << id(d) << ";\n";
  }
  out << "endmodule\n";

  if (uses_dff)
    out << "\nmodule rith_dff (input C, input D, output reg Q);\n"
           "  always @(posedge C) Q <= D;\nendmodule\n";
  if (uses_dffn)
    out << "\nmodule rith_dffn (input C, input D, output reg Q);\n"
           "  always @(negedge C) Q <= D;\nendmodule\n";
  if (uses_dffrs) out << "\n" << kRithDffrs;
  if (uses_dffnrs) out << "\n" << kRithDffnrs;
  if (uses_mux)
    out << "\nmodule rith_mux2 (input S, input A, input B, output Y);\n"
           "  assign Y = S ? B : A;\nendmodule\n";
}

}  // namespace rith
