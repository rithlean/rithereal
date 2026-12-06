// SPDX-License-Identifier: Apache-2.0
// Self-contained tests (no external framework, so the build needs no network).
#include <algorithm>
#include <bit>
#include <cctype>
#include <map>
#include <functional>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

#include <cmath>
#include <filesystem>
#include <fstream>
#include <random>

#include "rith/atpg.hpp"
#include "rith/chains.hpp"
#include "rith/cli.hpp"
#include "rith/eval.hpp"
#include "rith/fault.hpp"
#include "rith/design.hpp"
#include "rith/io.hpp"
#include "rith/plugin.hpp"
#include "rith/sat.hpp"
#include "rith/sdc.hpp"
#include "rith/scan.hpp"
#include "rith/sim.hpp"
#include "rith/stil.hpp"
#include "rith/testability.hpp"
#include "rith/testbench.hpp"
#include "rith/tpi.hpp"

namespace {

int g_failures = 0;
std::vector<std::pair<std::string, std::function<void()>>>& registry() {
  static std::vector<std::pair<std::string, std::function<void()>>> r;
  return r;
}
struct Register {
  Register(const char* n, std::function<void()> f) { registry().emplace_back(n, std::move(f)); }
};
#define TEST(name)                                  \
  void name();                                      \
  const Register reg_##name(#name, name);           \
  void name()
#define CHECK(cond)                                                                         \
  do {                                                                                      \
    if (!(cond)) {                                                                          \
      ++g_failures;                                                                         \
      std::cerr << "  " << __FILE__ << ":" << __LINE__ << ": CHECK(" #cond ") failed\n"; \
    }                                                                                       \
  } while (0)
#define CHECK_THROWS(expr, needle)                                                         \
  do {                                                                                     \
    bool thrown = false;                                                                   \
    try { expr; } catch (const std::exception& e) {                                       \
      thrown = std::string(e.what()).find(needle) != std::string::npos;                    \
      if (!thrown) std::cerr << "  unexpected message: " << e.what() << "\n";              \
    }                                                                                      \
    if (!thrown) {                                                                         \
      ++g_failures;                                                                        \
      std::cerr << "  " << __FILE__ << ":" << __LINE__ << ": expected error containing '" \
                << needle << "'\n";                                                        \
    }                                                                                      \
  } while (0)

const std::string kData = RITH_TEST_DATA;
rith::Netlist load(const std::string& f) { return rith::read_netlist_file(kData + "/" + f); }

rith::Netlist bench_str(const std::string& s) {
  std::istringstream in(s);
  return rith::read_bench(in);
}
rith::Netlist verilog_str(const std::string& s) {
  std::istringstream in(s);
  return rith::read_verilog(in);
}
std::string to_verilog(const rith::Netlist& nl) {
  std::ostringstream o;
  rith::write_verilog(o, nl);
  return o.str();
}
std::string to_bench(const rith::Netlist& nl) {
  std::ostringstream o;
  rith::write_bench(o, nl);
  return o.str();
}

// ---------------------------------------------------------------------------

TEST(c17_structure) {
  const auto nl = load("c17.bench");
  CHECK(nl.inputs().size() == 5);
  CHECK(nl.outputs().size() == 2);
  CHECK(nl.flops().empty());
  CHECK(nl.size() == 11);
  CHECK(nl.count(rith::GateType::Nand) == 6);
  CHECK(nl.depth() == 3);
  CHECK(nl.level(nl.find("11")) == 1);
  CHECK(nl.level(nl.find("16")) == 2);
  CHECK(nl.fanouts(nl.find("11")).size() == 2);
  CHECK(nl.fanouts(nl.find("16")).size() == 2);
  // Topological order: every gate comes after its fanins.
  std::vector<int> pos(nl.size());
  for (std::size_t i = 0; i < nl.topo_order().size(); ++i) pos[nl.topo_order()[i]] = static_cast<int>(i);
  for (rith::GateId g = 0; g < nl.size(); ++g)
    for (auto f : nl.fanins(g)) CHECK(pos[f] < pos[g]);
}

TEST(c17_exhaustive_simulation) {
  const auto nl = load("c17.bench");
  // Pattern p (0..31) sets input i to bit i of p.
  std::vector<rith::Word> pi(5, 0);
  for (int p = 0; p < 32; ++p)
    for (int i = 0; i < 5; ++i)
      if (p >> i & 1) pi[i] |= rith::Word{1} << p;
  const auto v = rith::simulate(nl, pi, {});
  const auto o22 = v[nl.find("22")], o23 = v[nl.find("23")];
  for (int p = 0; p < 32; ++p) {
    const bool i1 = p & 1, i2 = p >> 1 & 1, i3 = p >> 2 & 1, i6 = p >> 3 & 1, i7 = p >> 4 & 1;
    const bool n10 = !(i1 && i3), n11 = !(i3 && i6), n16 = !(i2 && n11), n19 = !(n11 && i7);
    CHECK(static_cast<bool>(o22 >> p & 1) == !(n10 && n16));
    CHECK(static_cast<bool>(o23 >> p & 1) == !(n16 && n19));
  }
}

TEST(s27_flops_are_cut) {
  const auto nl = load("s27.bench");
  CHECK(nl.inputs().size() == 4);
  CHECK(nl.flops().size() == 3);
  CHECK(nl.outputs().size() == 1);
  for (auto f : nl.flops()) CHECK(nl.level(f) == 0);
  // G11 = NOR(G5, G9) feeds flop G6 and NOT G17 even though it is defined late.
  CHECK(nl.fanouts(nl.find("G11")).size() == 3);
}

TEST(bench_verilog_roundtrip_is_equivalent) {
  for (const char* f : {"c17.bench", "s27.bench", "small_ref.bench"}) {
    const auto a = load(f);
    const auto b = verilog_str(to_verilog(a));
    const auto r = rith::compare_by_simulation(a, b);
    CHECK(r.equivalent);
    if (!r.equivalent) std::cerr << "  " << f << ": " << r.mismatch << "\n";
  }
}

TEST(verilog_writer_is_idempotent) {
  for (const char* f : {"c17.bench", "s27.bench", "yosys_small.v", "primitives.v"}) {
    const auto once = to_verilog(load(f));
    const auto twice = to_verilog(verilog_str(once));
    CHECK(once == twice);
  }
}

TEST(verilog_bench_verilog_keeps_one_clock) {
  // A converted .bench gets a rith_clk port; written back to .bench it must not
  // come back as a data input (it once did, and a second Verilog write failed).
  const auto v = verilog_str(to_verilog(load("s27.bench")));
  const auto b = to_bench(v);
  CHECK(b.find("INPUT(rith_clk)") == std::string::npos);
  const auto again = verilog_str(to_verilog(bench_str(b)));
  CHECK(again.inputs().size() == v.inputs().size());
  CHECK(rith::compare_by_simulation(v, again).equivalent);
}

TEST(output_that_is_also_an_input) {
  // c2670 style: INPUT(143) and OUTPUT(143). Verilog gets an output port 143_out.
  const auto a = bench_str("INPUT(143)\nINPUT(b)\nOUTPUT(143)\nOUTPUT(y)\ny = AND(143, b)\n");
  const auto text = to_verilog(a);
  CHECK(text.find("output \\143_out ;") != std::string::npos);
  const auto v = verilog_str(text);
  CHECK(v.outputs().size() == 2);
  const auto back = bench_str(to_bench(v));  // renamed output: a BUFF in .bench
  CHECK(back.outputs().size() == 2);
}

TEST(verilog_bus_assigns) {
  // What Yosys writes: part-selects, concatenations, multi-bit constants.
  const auto nl = verilog_str(
      "module m(a, b, y, z);\n input [3:0] a; input b; output [7:0] y; output [2:0] z;\n"
      " assign y[7:4] = { b, a[3], 2'b10 };\n assign { y[3:1], y[0] } = ~a;\n"
      " assign z = 0;\nendmodule\n");
  rith::Netlist n2 = nl;
  auto val = [&](const char* name, std::vector<int> in) {
    std::vector<rith::Word> pi;
    for (int x : in) pi.push_back(x ? ~rith::Word{0} : 0);
    const auto v = rith::simulate(n2, pi, {});
    for (const auto& [o, d] : n2.outputs())
      if (o == name) return static_cast<int>(v[d] & 1);
    return -1;
  };
  // inputs in order a[3], a[2], a[1], a[0], b
  CHECK(val("y[7]", {0, 0, 0, 0, 1}) == 1);
  CHECK(val("y[6]", {1, 0, 0, 0, 0}) == 1);
  CHECK(val("y[5]", {0, 0, 0, 0, 0}) == 1);
  CHECK(val("y[4]", {1, 1, 1, 1, 1}) == 0);
  CHECK(val("y[3]", {1, 0, 0, 0, 0}) == 0);
  CHECK(val("y[0]", {0, 0, 0, 0, 0}) == 1);
  CHECK(val("z[2]", {1, 1, 1, 1, 1}) == 0);
  CHECK_THROWS(verilog_str("module m(a, y); input [1:0] a; output [2:0] y; assign y = a; endmodule"),
               "assign of 2 bits to 3 bits");
}

TEST(yosys_async_flops_round_trip) {
  // $_DFF_PN0_ (active-low clear) and $_DFF_PN1_ (active-low preset) are read
  // as flops with asynchronous controls, written as rith_dffrs, and read back.
  const auto nl = verilog_str(
      "module m(clk, rn, d, q0, q1);\n input clk, rn, d; output q0, q1;\n"
      " \\$_DFF_PN0_ f0 (.C(clk), .R(rn), .D(d), .Q(q0));\n"
      " \\$_DFF_PN1_ f1 (.C(clk), .R(rn), .D(d), .Q(q1));\nendmodule\n");
  CHECK(nl.flops().size() == 2);
  for (auto f : nl.flops()) {
    const bool clear = nl.gate(f).name == "q0";
    CHECK((nl.gate(f).async_clear != rith::kNoGate) == clear);
    CHECK((nl.gate(f).async_preset != rith::kNoGate) == !clear);
  }
  CHECK(rith::async_inputs(nl).count("rn") == 1);
  const auto text = to_verilog(nl);
  CHECK(text.find("rith_dffrs") != std::string::npos);
  CHECK(text.find("module rith_dffrs") != std::string::npos);
  const auto back = verilog_str(text);
  CHECK(rith::async_inputs(back).count("rn") == 1);
  CHECK(rith::compare_by_simulation(nl, back).equivalent);
  const auto twice = verilog_str(to_verilog(back));  // fresh names on each pass
  CHECK(rith::compare_by_simulation(nl, twice).equivalent);
}

TEST(yosys_generic_cells) {
  const auto nl = load("yosys_small.v");
  CHECK(nl.name == "small");
  CHECK(nl.inputs().size() == 5);  // clk, a[1], a[0], b, sel
  CHECK(nl.flops().size() == 1);
  CHECK(nl.gate(nl.flops()[0]).clock == nl.find("clk"));
  CHECK(nl.find("a[1]") != rith::kNoGate);
  CHECK(nl.outputs().size() == 3);  // q, y[1], y[0]
  const auto r = rith::compare_by_simulation(nl, load("small_ref.bench"));
  CHECK(r.equivalent);
  if (!r.equivalent) std::cerr << "  " << r.mismatch << "\n";
}

TEST(bench_repeated_output_is_ignored) {
  const auto nl = bench_str("INPUT(a)\nOUTPUT(y)\nOUTPUT(y)\ny = NOT(a)\n");
  CHECK(nl.outputs().size() == 1);
  CHECK(nl.warnings.size() == 1);
}

TEST(verilog_primitives_and_constants) {
  const auto nl = load("primitives.v");
  CHECK(nl.name == "prim");
  CHECK(nl.inputs().size() == 3);
  const auto ref = bench_str(
      "INPUT(a)\nINPUT(b)\nINPUT(c)\nOUTPUT(y)\nOUTPUT(z)\n"
      "n1 = NAND(a, b)\nn2 = XOR(n1, c)\ny = NOT(n2)\nz = OR(a, c)\n");
  CHECK(rith::compare_by_simulation(nl, ref).equivalent);
}

TEST(verilog_to_bench_roundtrip) {
  const auto a = load("yosys_small.v");
  const auto b = bench_str(to_bench(a));
  CHECK(rith::compare_by_simulation(a, b).equivalent);
}

TEST(escaped_identifiers) {
  CHECK(rith::verilog_identifier("n12") == "n12");
  CHECK(rith::verilog_identifier("22") == "\\22 ");
  CHECK(rith::verilog_identifier("data[3]") == "\\data[3] ");
  CHECK(rith::verilog_identifier("wire") == "\\wire ");
}

TEST(equivalence_finds_a_bug) {
  const auto a = bench_str("INPUT(a)\nINPUT(b)\nOUTPUT(y)\ny = AND(a, b)\n");
  const auto b = bench_str("INPUT(a)\nINPUT(b)\nOUTPUT(y)\ny = OR(a, b)\n");
  const auto r = rith::compare_by_simulation(a, b);
  CHECK(!r.equivalent);
  CHECK(r.mismatch == "output y");
}

TEST(errors_are_reported) {
  CHECK_THROWS(bench_str("INPUT(x)\nOUTPUT(a)\na = AND(b, x)\nb = NOT(a)\n"), "combinational loop");
  CHECK_THROWS(bench_str("INPUT(x)\nOUTPUT(a)\na = NOT(x)\na = BUF(x)\n"), "more than one driver");
  CHECK_THROWS(bench_str("INPUT(x)\nOUTPUT(a)\na = AND(x, ghost)\n"), "undriven net(s): ghost");
  CHECK_THROWS(bench_str("INPUT(x)\nOUTPUT(a)\na = FOO(x)\n"), "unknown gate type");
  CHECK_THROWS(bench_str("INPUT(x)\nOUTPUT(a)\na = NOT(x, x)\n"), "has 2 inputs");
  CHECK_THROWS(verilog_str("module m(input a, output y); always @(a) y = a; endmodule"), "behavioural");
  CHECK_THROWS(verilog_str("module m(input a, output y); AND2_X1 u1 (.A1(a), .A2(a), .ZN(y)); endmodule"),
               "unknown cell 'AND2_X1'");
  CHECK_THROWS(verilog_str("module m(input [1:0] a, output y); buf (y, a); endmodule"), "2-bit connection");
  CHECK_THROWS(verilog_str("module a(); endmodule module b(); endmodule"), "more than one module");
}

rith::Library tiny_lib() { return rith::read_liberty_file(kData + "/tiny.lib"); }

TEST(liberty_cells) {
  const auto lib = tiny_lib();
  CHECK(lib.name == "tiny");
  CHECK(lib.cells.size() == 21);
  const auto* inv = lib.find("INV_X1");
  CHECK(inv && inv->pin("ZN") && inv->pin("ZN")->function == "!A");
  CHECK(inv && inv->pin("A")->dir == rith::LibPin::Dir::Input);
  const auto* dff = lib.find("DFF_X1");
  CHECK(dff && dff->flop && dff->flop->iq == "IQ" && dff->flop->clocked_on == "CK" && !dff->is_scan);
  const auto* sdff = lib.find("SDFF_X1");
  CHECK(sdff && sdff->is_scan);
  CHECK(sdff && sdff->pin("SE")->signal_type == "test_scan_enable");
  CHECK(sdff && sdff->pin("SI")->signal_type == "test_scan_in");
  CHECK(lib.find("DFFR_X1")->flop->clear == "!RN");
  CHECK(lib.find("DLH_X1")->has_latch);
}

TEST(liberty_function_precedence) {
  using Op = rith::LibExpr::Op;
  auto e = rith::parse_liberty_function("A ^ B & C");  // XOR binds tighter than AND
  CHECK(e.op == Op::And && e.args.size() == 2 && e.args[0].op == Op::Xor);
  e = rith::parse_liberty_function("A B | C'");  // juxtaposition is AND, ' is NOT
  CHECK(e.op == Op::Or && e.args[0].op == Op::And && e.args[1].op == Op::Not);
  e = rith::parse_liberty_function("!(A1 & A2 & A3)");
  CHECK(e.op == Op::Not && e.args[0].op == Op::And && e.args[0].args.size() == 3);
  e = rith::parse_liberty_function("1");
  CHECK(e.op == Op::Const1);
  CHECK_THROWS(rith::parse_liberty_function("(A & B"), "missing ')'");
}

TEST(design_compiler_style_netlist) {
  const auto lib = tiny_lib();
  const auto nl = rith::read_netlist_file(kData + "/dc_style.v", &lib);
  CHECK(nl.name == "counter_dc");
  CHECK(nl.flops().size() == 3);
  CHECK(nl.find("cnt[0]") != rith::kNoGate && nl.gate(nl.find("cnt[0]")).type == rith::GateType::Dff);
  CHECK(nl.gate(nl.find("cnt[0]")).clock == nl.find("clk"));
  CHECK(nl.warnings.empty());
  // The asynchronous clear of cnt_reg[1] is modelled: RN low clears it.
  const auto& c1 = nl.gate(nl.find("cnt[1]"));
  CHECK(c1.async_clear != rith::kNoGate && c1.async_preset == rith::kNoGate);
  CHECK((rith::async_inputs(nl) == std::map<std::string, bool>{{"rst_n", true}}));
  const auto r = rith::compare_by_simulation(nl, load("dc_style_ref.bench"));
  CHECK(r.equivalent);
  if (!r.equivalent) std::cerr << "  " << r.mismatch << "\n";
  // Mapped netlist -> generic Verilog -> back is still equivalent.
  const auto again = verilog_str(to_verilog(nl));
  CHECK(rith::compare_by_simulation(nl, again).equivalent);
}

TEST(liberty_errors) {
  const auto lib = tiny_lib();
  auto with_lib = [&](const std::string& src) {
    std::istringstream in(src);
    return rith::read_verilog(in, "<t>", &lib);
  };
  CHECK_THROWS(with_lib("module m(input a, output y); NOR9_X1 u (.A(a), .ZN(y)); endmodule"),
               "not in the Liberty library");
  CHECK_THROWS(with_lib("module m(input a, output y); INV_X1 u (.X(a), .ZN(y)); endmodule"), "has no pin 'X'");
  CHECK_THROWS(with_lib("module m(input a, output y); NAND2_X1 u (.A1(a), .ZN(y)); endmodule"),
               "no connection on input A2");
}

// ---------------------------------------------------------------------------
// Phase 1: faults, fault simulation, testability
// ---------------------------------------------------------------------------

// Reference: simulate the whole circuit with the fault injected, then compare
// every observation point with the good circuit. Slow but obviously correct.
rith::Word brute_force_detect(const rith::Netlist& nl, const rith::Fault& f, const std::vector<rith::Word>& pi,
                              const std::vector<rith::Word>& st) {
  using namespace rith;
  const auto good = simulate(nl, pi, st);
  const Word stuck = f.stuck_at_one ? kAllOnes : 0;
  std::vector<Word> v(nl.size(), 0);
  for (std::size_t i = 0; i < pi.size(); ++i) v[nl.inputs()[i]] = pi[i];
  for (std::size_t i = 0; i < st.size(); ++i) v[nl.flops()[i]] = st[i];
  for (GateId g : nl.topo_order()) {
    const GateType t = nl.gate(g).type;
    if (t != GateType::Input && t != GateType::Dff) {
      const auto fi = nl.fanins(g);
      v[g] = eval_gate(t, fi.size(), [&](std::size_t i) {
        return (f.gate == g && f.pin == static_cast<int>(i)) ? stuck : v[fi[i]];
      });
    }
    if (f.gate == g && f.pin == Fault::kOutputPin) v[g] = stuck;
  }
  Word det = 0;
  for (const auto& [name, d] : nl.outputs()) det |= v[d] ^ good[d];
  for (GateId ff : nl.flops()) {
    const GateId d = nl.fanins(ff)[0];
    const Word seen = (f.gate == ff && f.pin == 0) ? stuck : v[d];
    det |= seen ^ good[d];
  }
  return det;
}

TEST(c17_fault_list) {
  const auto nl = load("c17.bench");
  const auto all = rith::build_fault_list(nl, false);
  CHECK(all.uncollapsed == 34);  // 11 stems + 6 fanout branches, two faults each
  CHECK(all.faults.size() == 34);
  const auto fl = rith::build_fault_list(nl);
  CHECK(fl.uncollapsed == 34);
  CHECK(fl.faults.size() == 22);  // the textbook collapsed count for c17
  std::size_t w = 0;
  for (auto x : fl.weight) w += x;
  CHECK(w == 34);
}

TEST(fault_simulator_matches_brute_force) {
  const auto lib = tiny_lib();
  std::vector<rith::Netlist> designs;
  designs.push_back(load("c17.bench"));
  designs.push_back(load("s27.bench"));
  designs.push_back(load("small_ref.bench"));
  designs.push_back(rith::read_netlist_file(kData + "/dc_style.v", &lib));
  std::mt19937_64 rng(7);
  for (const auto& nl : designs) {
    const auto fl = rith::build_fault_list(nl, false);
    rith::FaultSimulator sim(nl, fl);
    for (int block = 0; block < 4; ++block) {
      std::vector<rith::Word> pi(nl.inputs().size()), st(nl.flops().size());
      for (auto& w : pi) w = rng();
      for (auto& w : st) w = rng();
      sim.simulate_block(pi, st, 0);  // valid = 0: just load the good values, drop nothing
      for (const auto& f : fl.faults) {
        const auto fast = sim.detect_mask(f), slow = brute_force_detect(nl, f, pi, st);
        CHECK(fast == slow);
        if (fast != slow) std::cerr << "  " << nl.name << ": " << rith::describe(nl, f) << "\n";
      }
    }
  }
}

TEST(collapsed_faults_are_really_equivalent) {
  // Every fault in a class must have the same detection mask as its representative.
  const auto nl = load("s27.bench");
  const auto all = rith::build_fault_list(nl, false);
  const auto col = rith::build_fault_list(nl, true);
  rith::FaultSimulator sim(nl, all);
  std::mt19937_64 rng(3);
  std::vector<rith::Word> pi(nl.inputs().size()), st(nl.flops().size());
  for (auto& w : pi) w = rng();
  for (auto& w : st) w = rng();
  sim.simulate_block(pi, st, 0);
  std::size_t distinct = 0;
  std::vector<rith::Word> masks;
  for (const auto& f : all.faults) masks.push_back(sim.detect_mask(f));
  // Faults with identical masks are a superset of the equivalence classes, so
  // the number of distinct masks can never exceed the number of classes.
  std::sort(masks.begin(), masks.end());
  distinct = static_cast<std::size_t>(std::unique(masks.begin(), masks.end()) - masks.begin());
  CHECK(distinct <= col.faults.size());
  CHECK(col.faults.size() < all.faults.size());
}

TEST(c17_reaches_full_coverage) {
  const auto nl = load("c17.bench");
  rith::FaultSimulator sim(nl, rith::build_fault_list(nl));
  std::vector<rith::Word> pi(5, 0);  // all 32 patterns in one block
  for (int p = 0; p < 32; ++p)
    for (int i = 0; i < 5; ++i)
      if (p >> i & 1) pi[i] |= rith::Word{1} << p;
  sim.simulate_block(pi, {}, (rith::Word{1} << 32) - 1);
  CHECK(sim.detected() == 22);
  CHECK(sim.coverage() == 1.0);
  CHECK(sim.coverage_uncollapsed() == 1.0);
  CHECK(sim.patterns_simulated() == 32);
  for (std::size_t i = 0; i < 22; ++i) CHECK(sim.first_detection(i) >= 0 && sim.first_detection(i) < 32);
}

TEST(random_patterns_and_redundant_fault) {
  // y = a OR (a AND b) is just y = a, so the AND gate is redundant logic. Two fault
  // classes can never be seen: {t SA0, b SA0, a->t SA0} and {b SA1}.
  const auto nl = bench_str("INPUT(a)\nINPUT(b)\nOUTPUT(y)\nt = AND(a, b)\ny = OR(a, t)\n");
  rith::FaultSimulator sim(nl, rith::build_fault_list(nl));
  const auto r = rith::run_random_patterns(sim, 10000, 1, 8);
  CHECK(r.detected == r.faults - 2);
  CHECK(r.patterns < 10000);  // stopped early once nothing new was found
  std::vector<std::string> undetected;
  for (std::size_t i = 0; i < r.faults; ++i)
    if (sim.status(i) == rith::FaultStatus::Undetected)
      undetected.push_back(rith::describe(nl, sim.fault_list().faults[i]));
  std::sort(undetected.begin(), undetected.end());
  CHECK((undetected == std::vector<std::string>{"b SA0", "b SA1"}));  // b SA0 represents its class
}

TEST(unobservable_logic_is_left_out) {
  // In dc_style.v, clk has no modelled pin and the half adder's S output is
  // unconnected, so faults there can never be seen and are counted as unused.
  const auto lib = tiny_lib();
  const auto nl = rith::read_netlist_file(kData + "/dc_style.v", &lib);
  const auto fl = rith::build_fault_list(nl);
  CHECK(fl.unused == 8);  // clk, the S net, and the two branches feeding it: 4 x 2
  rith::FaultSimulator sim(nl, fl);
  const auto r = rith::run_random_patterns(sim, 100000, 1, 64);
  CHECK(r.detected == r.faults - 1);  // only the tie-high redundancy in the MUX remains
  for (std::size_t i = 0; i < r.faults; ++i)
    if (sim.status(i) == rith::FaultStatus::Undetected)
      CHECK(rith::describe(nl, sim.fault_list().faults[i]) == "U6/$1 SA1");
}

rith::Netlist random_netlist(std::size_t inputs, std::size_t gates, std::size_t flops, std::uint64_t seed) {
  std::mt19937_64 rng(seed);
  std::ostringstream b;
  std::vector<std::string> names;
  for (std::size_t i = 0; i < inputs; ++i) { b << "INPUT(i" << i << ")\n"; names.push_back("i" + std::to_string(i)); }
  for (std::size_t i = 0; i < flops; ++i) names.push_back("q" + std::to_string(i));
  const char* types[] = {"AND", "NAND", "OR", "NOR", "XOR", "XNOR", "NOT", "BUFF"};
  for (std::size_t k = 0; k < gates; ++k) {
    const std::string t = types[rng() % 8];
    const std::size_t window = std::min<std::size_t>(names.size(), 200);
    auto pick = [&] { return names[names.size() - 1 - rng() % window]; };
    b << "n" << k << " = " << t << "(" << pick();
    if (t != "NOT" && t != "BUFF") b << ", " << pick();
    b << ")\n";
    names.push_back("n" + std::to_string(k));
  }
  for (std::size_t i = 0; i < flops; ++i) b << "q" << i << " = DFF(n" << gates / 2 + rng() % (gates / 2) << ")\n";
  for (std::size_t k = gates - 20; k < gates; ++k) b << "OUTPUT(n" << k << ")\n";
  return bench_str(b.str());
}

TEST(multithreaded_fault_simulation_is_deterministic) {
  const auto nl = random_netlist(40, 3000, 60, 11);
  const auto fl = rith::build_fault_list(nl);
  CHECK(fl.faults.size() > 1000);  // enough faults to spread across threads
  rith::FaultSimulator one(nl, fl, 1), many(nl, fl, 4);
  const auto r1 = rith::run_random_patterns(one, 2048, 5);
  const auto r4 = rith::run_random_patterns(many, 2048, 5);
  CHECK(r1.detected == r4.detected);
  CHECK(r1.patterns == r4.patterns);
  for (std::size_t i = 0; i < fl.faults.size(); ++i) {
    CHECK(one.status(i) == many.status(i));
    CHECK(one.first_detection(i) == many.first_detection(i));
  }
}

TEST(scoap_c17) {
  const auto nl = load("c17.bench");
  const auto s = rith::compute_scoap(nl);
  auto id = [&](const char* n) { return nl.find(n); };
  CHECK(s.cc0[id("1")] == 1 && s.cc1[id("1")] == 1);
  CHECK(s.cc0[id("10")] == 3 && s.cc1[id("10")] == 2);  // NAND(1,3)
  CHECK(s.cc0[id("16")] == 4 && s.cc1[id("16")] == 2);  // NAND(2, 11)
  CHECK(s.co[id("22")] == 0 && s.co[id("23")] == 0);
  CHECK(s.co[id("10")] == 3);  // CO(22) + CC1(16) + 1
  CHECK(s.co[id("16")] == 3);  // min over both branches: 0 + CC1(10) + 1 = 3, 0 + CC1(19) + 1 = 3
}

TEST(scoap_flops_and_constants) {
  const auto nl = load("s27.bench");
  const auto s = rith::compute_scoap(nl);
  for (auto f : nl.flops()) CHECK(s.cc0[f] == 1 && s.cc1[f] == 1);
  CHECK(s.co[nl.find("G10")] == 0);  // drives a flop's D pin: a pseudo-output
  const auto k = bench_str("INPUT(a)\nOUTPUT(y)\nz = CONST0()\ny = AND(a, z)\n");
  const auto sk = rith::compute_scoap(k);
  CHECK(sk.cc1[k.find("y")] >= rith::kScoapInf);  // y can never be 1
  CHECK(sk.co[k.find("a")] >= rith::kScoapInf);   // a is never observable
}

TEST(cop_matches_exhaustive_probability) {
  // On a fanout-free circuit COP is exact, so compare it with brute force.
  const auto nl = bench_str(
      "INPUT(a)\nINPUT(b)\nINPUT(c)\nINPUT(d)\nOUTPUT(y)\n"
      "t = NAND(a, b)\nu = NOR(c, d)\ny = XOR(t, u)\n");
  const auto c = rith::compute_cop(nl);
  std::vector<rith::Word> pi(4, 0);
  for (int p = 0; p < 16; ++p)
    for (int i = 0; i < 4; ++i)
      if (p >> i & 1) pi[i] |= rith::Word{1} << p;
  const auto v = rith::simulate(nl, pi, {});
  const rith::Word m = 0xFFFF;
  for (rith::GateId g = 0; g < nl.size(); ++g) {
    const double exact = std::popcount(v[g] & m) / 16.0;
    CHECK(std::abs(c.p1[g] - exact) < 1e-12);
  }
  CHECK(std::abs(c.p1[nl.find("t")] - 0.75) < 1e-12);
  CHECK(std::abs(c.obs[nl.find("y")] - 1.0) < 1e-12);
  CHECK(std::abs(c.obs[nl.find("a")] - 0.5) < 1e-12);  // needs b = 1
  // Stem fault detection probability vs fault simulation over all 16 patterns.
  rith::FaultSimulator sim(nl, rith::build_fault_list(nl, false));
  sim.simulate_block(pi, {}, 0);
  for (const auto& f : sim.fault_list().faults) {
    if (f.pin != rith::Fault::kOutputPin) continue;
    const double exact = std::popcount(sim.detect_mask(f) & m) / 16.0;
    const double cop = f.stuck_at_one ? c.detect_sa1(f.gate) : c.detect_sa0(f.gate);
    CHECK(std::abs(cop - exact) < 1e-12);
  }
}

}  // namespace

int main() {
  int failed_tests = 0;
  for (const auto& [name, fn] : registry()) {
    const int before = g_failures;
    try {
      fn();
    } catch (const std::exception& e) {
      ++g_failures;
      std::cerr << "  uncaught exception: " << e.what() << "\n";
    }
    const bool ok = g_failures == before;
    failed_tests += !ok;
    std::cout << (ok ? "[ pass ] " : "[ FAIL ] ") << name << "\n";
  }
  std::cout << registry().size() - failed_tests << "/" << registry().size() << " tests passed\n";
  return failed_tests == 0 ? 0 : 1;
}

// ---------------------------------------------------------------------------
// Structural view and scan insertion
// ---------------------------------------------------------------------------
namespace {

rith::Design design_file(const std::string& f) { return rith::read_verilog_design_file(kData + "/" + f); }
std::string design_text(const rith::Design& d) {
  std::ostringstream o;
  rith::write_verilog_design(o, d);
  return o.str();
}
rith::Design design_str(const std::string& s) {
  std::istringstream in(s);
  return rith::read_verilog_design(in);
}

}  // namespace

TEST(design_roundtrip_keeps_cells_and_buses) {
  const auto lib = tiny_lib();
  for (const char* f : {"dc_style.v", "scan_domains.v", "yosys_small.v", "primitives.v"}) {
    const auto d = design_file(f);
    const auto text = design_text(d);
    const auto again = design_str(text);
    CHECK(design_text(again) == text);  // writer is idempotent
    const auto a = rith::elaborate(d, &lib).netlist;
    const auto b = rith::elaborate(again, &lib).netlist;
    const auto r = rith::compare_by_simulation(a, b);
    CHECK(r.equivalent);
    if (!r.equivalent) std::cerr << "  " << f << ": " << r.mismatch << "\n";
  }
  const auto d = design_file("scan_domains.v");
  const auto text = design_text(d);
  CHECK(text.find("output [1:0] q;") != std::string::npos);
  CHECK(text.find("wire   [3:0] spare;") != std::string::npos);
  CHECK(text.find("DFFR_X1 \\r2_reg[0]  (") != std::string::npos);
  CHECK(text.find("assign q[1] = spare[2];") != std::string::npos);
  CHECK(d.ports.size() == 11 && d.ports[6].name == "bus[1]");
}

TEST(scan_cells_are_found_by_function) {
  const auto lib = tiny_lib();
  auto pins = rith::find_scan_pins(*lib.find("SDFF_X1"));
  CHECK(pins && pins->si == "SI" && pins->se == "SE" && pins->se_active_high);
  pins = rith::find_scan_pins(*lib.find("SDFFN_X1"));  // named SEN, active low, no signal_type
  CHECK(pins && pins->si == "SI" && pins->se == "SEN" && !pins->se_active_high);
  CHECK(!rith::find_scan_pins(*lib.find("DFF_X1")));
  auto eq = [&](const char* from) {
    auto e = rith::find_scan_equivalent(lib, *lib.find(from));
    return e ? e->cell->name : std::string("none");
  };
  CHECK(eq("DFF_X1") == "SDFF_X1");
  // DFFR_X1 has QN but SDFFR_X1 has not: fine only when QN is not used.
  CHECK(eq("DFFR_X1") == "none");
  const std::vector<std::string> only_q = {"Q"};
  const auto r_q = rith::find_scan_equivalent(lib, *lib.find("DFFR_X1"), &only_q);
  CHECK(r_q && r_q->cell->name == "SDFFR_X1");
  CHECK(eq("DFFN_X1") == "SDFFN_X1");
  CHECK(eq("DFFQN_X1") == "SDFFQN_X1");
  CHECK(eq("SDFF_X1") == "SDFF_X1");   // already a scan cell
  CHECK(eq("DFFE_X1") == "none");
}

TEST(scan_insertion_dc_style) {
  const auto lib = tiny_lib();
  auto d = design_file("dc_style.v");
  const auto before = rith::elaborate(d, &lib);
  const auto r = rith::insert_scan(d, lib);
  CHECK(r.chains.size() == 1);
  CHECK(r.scanned() == 3 && r.replaced == 2 && r.restitched == 1 && r.excluded.empty());
  CHECK(r.replaced_cells.at("DFF_X1") == "SDFF_X1" && r.replaced_cells.at("DFFR_X1") == "SDFFR_X1");
  const auto after = rith::elaborate(d, &lib);
  const auto m = rith::verify_mission_mode(before, after, r);
  CHECK(m.ok);
  if (!m.ok) std::cerr << "  " << m.message << "\n";
  const auto s = rith::verify_shift(after, r);
  CHECK(s.ok);
  if (!s.ok) std::cerr << "  " << s.message << "\n";
  // The written netlist reads back to the same thing.
  const auto again = rith::elaborate(design_str(design_text(d)), &lib);
  CHECK(rith::verify_shift(again, r).ok);
  CHECK(design_text(d).find("SDFFR_X1 \\cnt_reg[1]  ( .D(n3), .RN(rst_n), .CK(clk), .Q(\\cnt[1] ), .SI(") !=
        std::string::npos);
}

TEST(scan_insertion_clock_domains) {
  const auto lib = tiny_lib();
  auto d = design_file("scan_domains.v");
  const auto before = rith::elaborate(d, &lib);
  const auto r = rith::insert_scan(d, lib);
  // clk1 rising (r1, r2, r3, r9), clk1 falling (r4), clk2 falling (r5, clocked
  // through an inverter) and clk2 rising (r6). r7 has a gated clock and r8 has
  // no scan version.
  CHECK(r.chains.size() == 4);
  CHECK(r.scanned() == 7);
  CHECK(r.excluded.size() == 2);
  std::map<std::string, std::size_t> len;
  for (const auto& c : r.chains) len[c.clock + (c.falling_edge ? "-" : "+")] = c.cells.size();
  CHECK(len["clk1+"] == 4 && len["clk1-"] == 1 && len["clk2-"] == 1 && len["clk2+"] == 1);
  bool inverted = false;
  for (const auto& c : r.chains) inverted |= c.inverted();
  CHECK(inverted);  // r3 only has QN
  const auto after = rith::elaborate(d, &lib);
  CHECK(rith::verify_mission_mode(before, after, r).ok);
  const auto s = rith::verify_shift(after, r);
  CHECK(s.ok);
  if (!s.ok) std::cerr << "  " << s.message << "\n";
  // The active-low scan enable of SDFFN_X1 got an inverter.
  bool has_inv = false;
  for (const auto& i : d.instances) has_inv |= i.name == "rith_se_inv";
  CHECK(has_inv);
}

TEST(scan_chain_count_and_balance) {
  const auto lib = tiny_lib();
  {
    auto d = design_file("scan_domains.v");
    rith::ScanConfig cfg;
    cfg.chains = 6;
    const auto r = rith::insert_scan(d, lib, cfg);
    CHECK(r.chains.size() == 6);
    std::size_t longest = 0;
    for (const auto& c : r.chains) longest = std::max(longest, c.cells.size());
    CHECK(longest == 2);  // the 4 clk1 rising flops get the 2 spare chains: 2 + 1 + 1
    CHECK(rith::verify_shift(rith::elaborate(d, &lib), r).ok);
  }
  {
    auto d = design_file("scan_domains.v");
    rith::ScanConfig cfg;
    cfg.max_length = 3;
    const auto r = rith::insert_scan(d, lib, cfg);
    CHECK(r.chains.size() == 5);
  }
  {
    auto d = design_file("scan_domains.v");
    rith::ScanConfig cfg;
    cfg.chains = 3;
    CHECK_THROWS(rith::insert_scan(d, lib, cfg), "clock domains");
  }
  {
    auto d = design_file("scan_domains.v");
    rith::ScanConfig cfg;
    cfg.so_prefix = "y";  // "y1" is already an output
    CHECK_THROWS(rith::insert_scan(d, lib, cfg), "'y1' is already used");
  }
}

TEST(scan_checks_catch_a_broken_chain) {
  const auto lib = tiny_lib();
  auto d = design_file("scan_domains.v");
  const auto before = rith::elaborate(d, &lib);
  const auto r = rith::insert_scan(d, lib);
  const rith::ScanChain* longest = &r.chains[0];
  for (const auto& c : r.chains)
    if (c.cells.size() > longest->cells.size()) longest = &c;
  // Feed the third cell from the scan-in port: the second cell is skipped.
  auto broken = d;
  auto& third = broken.instances[longest->cells[2].instance];
  third.connect(longest->cells[2].si_pin, broken.find_net(longest->si_port));
  const auto s = rith::verify_shift(rith::elaborate(broken, &lib), r);
  CHECK(!s.ok && s.message.find("does not hold") != std::string::npos);
  // Driving a flop's D from the scan-in port changes mission mode.
  auto changed = d;
  auto& first = changed.instances[longest->cells[0].instance];
  first.connect("D", changed.find_net(longest->si_port));
  const auto m = rith::verify_mission_mode(before, rith::elaborate(changed, &lib), r);
  CHECK(!m.ok && m.message.find("next state of flop") != std::string::npos);
}

TEST(physical_only_cells_are_ignored) {
  // A routed netlist from OpenROAD lists fill and tap cells with no pins;
  // they are rarely in the Liberty file and carry no logic.
  const auto lib = tiny_lib();
  auto d = design_file("dc_style.v");
  const auto plain = rith::elaborate(d, &lib);
  std::string text = design_text(d);
  const auto end = text.rfind("endmodule");
  text.insert(end, "  FILL_X8 FILLER_0_0 ();\n  TAPCELL_X1 TAP_1 ();\n");
  const auto e = rith::elaborate(design_str(text), &lib);
  CHECK(e.netlist.size() == plain.netlist.size());
  CHECK(!e.netlist.warnings.empty() && e.netlist.warnings.back().find("2 instance(s)") != std::string::npos);
  // A connected cell that is missing from the library is still an error.
  text.insert(text.rfind("endmodule"), "  MYSTERY_X1 m1 ( .A(clk) );\n");
  bool threw = false;
  try {
    rith::elaborate(design_str(text), &lib);
  } catch (const std::exception& ex) {
    threw = std::string(ex.what()).find("MYSTERY_X1") != std::string::npos;
  }
  CHECK(threw);
}

TEST(scan_outputs) {
  const auto lib = tiny_lib();
  auto d = design_file("dc_style.v");
  const auto r = rith::insert_scan(d, lib);
  std::ostringstream def, stil, dofile, proc, report;
  rith::write_def_scanchains(def, d, r);
  rith::write_stil_protocol(stil, d, r);
  rith::write_tessent_dofile(dofile, d, r, "counter_dc.testproc");
  rith::write_tessent_testproc(proc, d, r);
  rith::write_scan_report(report, d, r);
  CHECK(def.str().find("SCANCHAINS 1 ;") != std::string::npos);
  CHECK(def.str().find("cnt_reg\\[0\\] ( IN SI ) ( OUT Q )") != std::string::npos);
  CHECK(def.str().find("+ START PIN test_si1") != std::string::npos);
  CHECK(def.str().find("+ FLOATING") != std::string::npos);
  // OpenROAD's scan_opt needs each chain as one ORDERED list.
  std::ostringstream def_ordered;
  rith::write_def_scanchains(def_ordered, d, r, rith::DefOrder::Ordered);
  CHECK(def_ordered.str().find("+ ORDERED") != std::string::npos);
  CHECK(def_ordered.str().find("FLOATING") == std::string::npos);
  CHECK(stil.str().find("ScanLength 3;") != std::string::npos);
  CHECK(stil.str().find("\"test_si1\" In { ScanIn; }") != std::string::npos);
  CHECK(dofile.str().find("add_scan_chains chain1 grp1 test_si1 test_so1") != std::string::npos);
  CHECK(proc.str().find("apply shift 3 ;") != std::string::npos);
  CHECK(report.str().find("DFF_X1 -> SDFF_X1") != std::string::npos);
  // The asynchronous reset is held off in test_setup and while shifting.
  CHECK((r.resets == std::map<std::string, bool>{{"rst_n", true}}));
  CHECK(stil.str().find("\"test_se\" = 1; \"rst_n\" = 1; \"_so\"") != std::string::npos);
  CHECK(stil.str().find("\"test_se\" = 0; \"rst_n\" = 1; }") != std::string::npos);
  CHECK(dofile.str().find("add_clocks 1 rst_n") != std::string::npos);
  CHECK(proc.str().find("force rst_n 1 ;") != std::string::npos);
}

// ---------------------------------------------------------------------------
// Test point insertion
// ---------------------------------------------------------------------------
namespace {

// A circuit that random patterns struggle with: y = AND of 16 inputs feeds an
// XOR with more logic behind it, so faults behind the wide AND are rarely seen.
rith::Netlist hard_netlist() {
  std::ostringstream b;
  for (int i = 0; i < 20; ++i) b << "INPUT(i" << i << ")\n";
  b << "OUTPUT(y)\nOUTPUT(z)\n";
  b << "a0 = AND(i0, i1, i2, i3)\na1 = AND(i4, i5, i6, i7)\na2 = AND(i8, i9, i10, i11)\n"
       "a3 = AND(i12, i13, i14, i15)\nw = AND(a0, a1, a2, a3)\n"
       "x0 = XOR(i16, i17)\nx1 = AND(w, x0)\nx2 = OR(x1, i18)\ny = AND(x2, i19)\n"
       "z = NOR(a0, a2)\n";
  return bench_str(b.str());
}

}  // namespace

TEST(tpi_cop_matches_the_inserted_logic) {
  // The virtual COP of a netlist with test points must agree with plain COP on
  // the netlist that really contains them (enable tied to 1).
  const auto nl = random_netlist(30, 800, 20, 7);
  std::vector<rith::TestPoint> tps;
  std::mt19937_64 rng(3);
  for (int k = 0; k < 12; ++k) {
    rith::GateId g;
    do g = static_cast<rith::GateId>(rng() % nl.size());
    while (rith::is_source(nl.gate(g).type));
    tps.push_back({g, static_cast<rith::TpKind>(k % 3)});
  }
  const auto v = rith::compute_cop_with(nl, tps);
  const auto applied = rith::apply_test_points(nl, tps, "");
  const auto c = rith::compute_cop(applied);
  for (rith::GateId g = 0; g < nl.size(); ++g) {
    const rith::GateId a = applied.find(nl.gate(g).name);
    CHECK(a != rith::kNoGate);
    CHECK(std::abs(v.p1[g] - c.p1[a]) < 1e-9);
    CHECK(std::abs(v.obs[g] - c.obs[a]) < 1e-9);
  }
}

TEST(tpi_raises_random_pattern_coverage) {
  const auto nl = hard_netlist();
  rith::TpiConfig cfg;
  cfg.max_points = 4;
  cfg.patterns = 256;
  cfg.threads = 2;
  const auto r = rith::select_test_points(nl, cfg);
  CHECK(!r.points.empty() && r.points.size() <= 4);
  CHECK(r.cost.size() == r.points.size() + 1);
  CHECK(r.cost.back() < r.cost.front());
  const auto before = rith::random_coverage(nl, {}, 256, 5);
  const auto after = rith::random_coverage(nl, r.points, 256, 5);
  CHECK(before.faults == after.faults);  // the same original faults are counted
  CHECK(after.detected > before.detected);
  // Selection is deterministic whatever the thread count.
  cfg.threads = 1;
  CHECK(rith::select_test_points(nl, cfg).points == r.points);
}

TEST(tpi_skips_dead_logic) {
  // d drives nothing observable: no test point should go there.
  auto nl = bench_str(
      "INPUT(a)\nINPUT(b)\nINPUT(c)\nOUTPUT(y)\n"
      "d = AND(a, b, c)\ne = NOT(d)\ny = OR(a, b)\n");
  rith::TpiConfig cfg;
  cfg.patterns = 64;
  const auto r = rith::select_test_points(nl, cfg);
  for (const auto& tp : r.points) CHECK(nl.gate(tp.net).name != "d" && nl.gate(tp.net).name != "e");
  const auto cov = rith::random_coverage(nl, {}, 64);
  CHECK(cov.unused > 0 && cov.coverage() == 1.0);
}

TEST(tpi_fixed_inputs_hold_their_value) {
  // With b held at 0, nothing through the AND can be detected.
  const auto nl = bench_str("INPUT(a)\nINPUT(b)\nOUTPUT(y)\ny = AND(a, b)\n");
  rith::FaultSimulator sim(nl, rith::build_fault_list(nl, false));
  const std::pair<std::size_t, bool> fix[] = {{1, false}};
  const auto r = rith::run_random_patterns(sim, 256, 1, 0, fix);
  CHECK(r.patterns == 256);  // patience 0: no early stop
  for (std::size_t i = 0; i < r.faults; ++i) {
    const auto d = rith::describe(nl, sim.fault_list().faults[i]);
    const bool seen = sim.status(i) == rith::FaultStatus::Detected;
    CHECK(seen == (d == "y SA1" || d == "b SA1"));
  }
}

TEST(tpi_design_insertion_keeps_mission_mode) {
  const auto lib = tiny_lib();
  auto d = design_file("dc_style.v");
  const auto before = rith::elaborate(d, &lib);
  const std::vector<std::pair<std::string, rith::TpKind>> pts = {
      {"n4", rith::TpKind::Control1}, {"n6", rith::TpKind::Control0}, {"n5", rith::TpKind::Observe}};
  const auto ins = rith::insert_test_points(d, lib, pts);
  CHECK(ins.flops == 3);
  CHECK(ins.gates == 6);  // tiny.lib has no AND2/OR2: each control point is NAND2 + NAND2 + INV
  CHECK(ins.clock == "clk");
  const auto after = rith::elaborate(d, &lib);
  rith::ScanResult tie;
  tie.se_port = "tp_en";
  const auto m = rith::verify_mission_mode(before, after, tie);
  CHECK(m.ok);
  if (!m.ok) std::cerr << "  " << m.message << "\n";
  // The new flops then go on a scan chain like any other.
  const auto r = rith::insert_scan(d, lib);
  CHECK(r.scanned() == 6);
  CHECK(rith::verify_shift(rith::elaborate(d, &lib), r).ok);
  CHECK_THROWS(rith::insert_test_points(d, lib, pts), "tp_en");  // enable port already there
  auto fresh = design_file("dc_style.v");
  const auto w = rith::insert_test_points(fresh, lib, {{"no_such_net", rith::TpKind::Observe}});
  CHECK(w.flops == 0 && w.warnings.size() == 1);
}

// ---------------------------------------------------------------------------
// ATPG
// ---------------------------------------------------------------------------
namespace {

// A small random circuit with every gate type, including MUX and XOR.
rith::Netlist small_random_netlist(std::size_t inputs, std::size_t gates, std::size_t flops, std::uint64_t seed) {
  std::mt19937_64 rng(seed);
  std::ostringstream b;
  std::vector<std::string> names;
  for (std::size_t i = 0; i < inputs; ++i) { b << "INPUT(i" << i << ")\n"; names.push_back("i" + std::to_string(i)); }
  for (std::size_t i = 0; i < flops; ++i) names.push_back("q" + std::to_string(i));
  const char* types[] = {"AND", "NAND", "OR", "NOR", "XOR", "XNOR", "NOT", "BUFF", "MUX"};
  // Tie-offs, as synthesis leaves them (1'b0 / 1'b1 pins).
  if (seed % 3 == 0) {
    b << "k0 = CONST0()\nk1 = CONST1()\n";
    names.push_back("k0");
    names.push_back("k1");
  }
  for (std::size_t k = 0; k < gates; ++k) {
    const std::string t = types[rng() % 9];
    auto pick = [&] { return names[names.size() - 1 - rng() % std::min<std::size_t>(names.size(), 12)]; };
    b << "n" << k << " = " << t << "(" << pick();
    const std::size_t extra = (t == "NOT" || t == "BUFF") ? 0 : t == "MUX" ? 2 : 1 + rng() % 2;
    for (std::size_t e = 0; e < extra; ++e) b << ", " << pick();
    b << ")\n";
    names.push_back("n" + std::to_string(k));
  }
  for (std::size_t i = 0; i < flops; ++i) b << "q" << i << " = DFF(n" << gates / 2 + rng() % (gates / 2) << ")\n";
  for (std::size_t k = gates - 4; k < gates; ++k) b << "OUTPUT(n" << k << ")\n";
  return bench_str(b.str());
}

// Whether each uncollapsed fault is testable, by trying every source assignment.
std::vector<bool> brute_force_testable(const rith::Netlist& nl, const rith::FaultList& fl,
                                       const rith::HeldInputs& hold = {}) {
  const std::size_t pis = nl.inputs().size(), nfl = nl.flops().size(), n = pis + nfl;
  std::vector<std::pair<std::size_t, bool>> held;  // input position, value
  for (const auto& [g, v] : hold)
    for (std::size_t i = 0; i < pis; ++i)
      if (nl.inputs()[i] == g) held.emplace_back(i, v);
  std::vector<bool> testable(fl.faults.size(), false);
  rith::FaultSimulator sim(nl, fl, 1);
  for (std::uint64_t base = 0; base < (std::uint64_t{1} << n); base += 64) {
    std::vector<rith::Word> pi(pis, 0), st(nfl, 0);
    for (std::uint64_t k = 0; k < 64 && base + k < (std::uint64_t{1} << n); ++k)
      for (std::size_t i = 0; i < n; ++i)
        if ((base + k) >> i & 1) (i < pis ? pi[i] : st[i - pis]) |= rith::Word{1} << k;
    sim.simulate_block(pi, st, 0);  // valid = 0: compute good values, drop nothing
    const std::uint64_t left = (std::uint64_t{1} << n) - base;
    rith::Word valid = left >= 64 ? rith::kAllOnes : (rith::Word{1} << left) - 1;
    for (const auto& [i, v] : held) valid &= v ? pi[i] : ~pi[i];  // only assignments that keep the held values
    for (std::size_t i = 0; i < fl.faults.size(); ++i)
      if (sim.detect_mask(fl.faults[i]) & valid) testable[i] = true;
  }
  return testable;
}

// Does this cube (X filled with `fill`) detect the fault?
bool cube_detects(const rith::Netlist& nl, const rith::Fault& f, const rith::TestCube& c, std::uint64_t fill) {
  const std::size_t pis = nl.inputs().size(), nfl = nl.flops().size();
  std::vector<rith::Word> pi(pis, 0), st(nfl, 0);
  for (std::size_t i = 0; i < c.size(); ++i) {
    const bool v = c[i] < 0 ? (fill >> (i % 64) & 1) : c[i] == 1;
    if (v) (i < pis ? pi[i] : st[i - pis]) = 1;
  }
  rith::FaultList one;
  one.faults = {f};
  one.weight = {1};
  rith::FaultSimulator sim(nl, one, 1);
  sim.simulate_block(pi, st, 0);
  return sim.detect_mask(f) & 1;
}

void check_podem_against_brute_force(const rith::Netlist& nl, const char* what) {
  const auto fl = rith::build_fault_list(nl, false);
  const auto testable = brute_force_testable(nl, fl);
  for (bool learning : {false, true}) {
  rith::Podem podem(nl, learning);
  rith::PodemConfig cfg;
  cfg.backtrack_limit = 0;  // complete search: never abort
  cfg.learning = learning;
  for (std::size_t i = 0; i < fl.faults.size(); ++i) {
    const auto r = podem.generate(fl.faults[i], cfg);
    const bool ok = testable[i] ? r.outcome == rith::AtpgOutcome::Detected : r.outcome == rith::AtpgOutcome::Redundant;
    CHECK(ok);
    if (!ok) {
      std::cerr << "  " << what << ": " << rith::describe(nl, fl.faults[i]) << " is "
                << (testable[i] ? "testable" : "untestable") << " but PODEM" << (learning ? " with learning" : "")
                << " says " << rith::to_string(r.outcome) << "\n";
      return;
    }
    if (r.outcome == rith::AtpgOutcome::Detected) {
      // Every X really is a don't care: any fill must detect the fault.
      for (std::uint64_t fill : {std::uint64_t{0}, ~std::uint64_t{0}, std::uint64_t{0x5555555555555555}}) {
        const bool d = cube_detects(nl, fl.faults[i], r.cube, fill);
        CHECK(d);
        if (!d) {
          std::cerr << "  " << what << ": cube for " << rith::describe(nl, fl.faults[i]) << " fails\n";
          return;
        }
      }
    }
  }
  }
}

// Every learned implication n = v => m = w must hold for every source assignment.
void check_learned_implications(const rith::Netlist& nl, const char* what) {
  const rith::Podem podem(nl, true);
  const auto imps = podem.learned_implications();
  const std::size_t pis = nl.inputs().size(), nfl = nl.flops().size(), n = pis + nfl;
  for (std::uint64_t base = 0; base < (std::uint64_t{1} << n); base += 64) {
    std::vector<rith::Word> pi(pis, 0), st(nfl, 0);
    for (std::uint64_t k = 0; k < 64 && base + k < (std::uint64_t{1} << n); ++k)
      for (std::size_t i = 0; i < n; ++i)
        if ((base + k) >> i & 1) (i < pis ? pi[i] : st[i - pis]) |= rith::Word{1} << k;
    const auto v = rith::simulate(nl, pi, st);
    const std::uint64_t left = (std::uint64_t{1} << n) - base;
    const rith::Word valid = left >= 64 ? rith::kAllOnes : (rith::Word{1} << left) - 1;
    for (const auto& im : imps) {
      const rith::Word when = (im.v ? v[im.n] : ~v[im.n]) & valid;
      const rith::Word holds = im.w ? v[im.m] : ~v[im.m];
      const bool ok = (when & ~holds) == 0;
      CHECK(ok);
      if (!ok) {
        std::cerr << "  " << what << ": learned " << nl.gate(im.n).name << "=" << im.v << " => " << nl.gate(im.m).name
                  << "=" << im.w << " is false\n";
        return;
      }
    }
  }
}

// The SAT engine must give the same verdicts as brute force, and its cubes
// must detect the fault.
void check_sat_against_brute_force(const rith::Netlist& nl, const char* what) {
  const auto fl = rith::build_fault_list(nl, false);
  const auto testable = brute_force_testable(nl, fl);
  rith::SatTestGenerator sat(nl);
  for (std::size_t i = 0; i < fl.faults.size(); ++i) {
    const auto r = sat.generate(fl.faults[i]);
    const bool ok = testable[i] ? r.outcome == rith::AtpgOutcome::Detected : r.outcome == rith::AtpgOutcome::Redundant;
    CHECK(ok);
    if (!ok) {
      std::cerr << "  " << what << ": " << rith::describe(nl, fl.faults[i]) << " is "
                << (testable[i] ? "testable" : "untestable") << " but SAT says " << rith::to_string(r.outcome) << "\n";
      return;
    }
    if (r.outcome == rith::AtpgOutcome::Detected) {
      const bool d = cube_detects(nl, fl.faults[i], r.cube, 0);
      CHECK(d);
      if (!d) {
        std::cerr << "  " << what << ": SAT cube for " << rith::describe(nl, fl.faults[i]) << " fails\n";
        return;
      }
    }
  }
}

}  // namespace

TEST(podem_matches_brute_force_on_benchmarks) {
  check_podem_against_brute_force(load("c17.bench"), "c17");
  check_podem_against_brute_force(load("s27.bench"), "s27");
  // y = a OR (a AND b) has redundant faults.
  check_podem_against_brute_force(bench_str("INPUT(a)\nINPUT(b)\nOUTPUT(y)\nt = AND(a, b)\ny = OR(a, t)\n"), "redundant");
}

TEST(podem_matches_brute_force_on_random_circuits) {
  // Fuzzing: every gate type, reconvergence, flops. Any disagreement is a bug
  // in PODEM or in the fault simulator.
  for (std::uint64_t seed = 1; seed <= 150; ++seed) {
    const auto nl = small_random_netlist(4 + seed % 6, 20 + seed % 40, seed % 4, seed);
    const std::string what = "random circuit seed " + std::to_string(seed);
    const int before = g_failures;
    check_podem_against_brute_force(nl, what.c_str());
    if (g_failures != before) return;
  }
}

TEST(sat_atpg_matches_brute_force) {
  check_sat_against_brute_force(load("c17.bench"), "c17");
  check_sat_against_brute_force(load("s27.bench"), "s27");
  check_sat_against_brute_force(bench_str("INPUT(a)\nINPUT(b)\nOUTPUT(y)\nt = AND(a, b)\ny = OR(a, t)\n"), "redundant");
  for (std::uint64_t seed = 1; seed <= 300; ++seed) {
    const auto nl = small_random_netlist(4 + seed % 6, 20 + seed % 40, seed % 4, seed);
    const std::string what = "random circuit seed " + std::to_string(seed);
    const int before = g_failures;
    check_sat_against_brute_force(nl, what.c_str());
    if (g_failures != before) return;
  }
}

// Held inputs: both engines must find a test exactly when one exists with the
// held values, and the cube must carry them.
TEST(atpg_respects_held_inputs) {
  for (std::uint64_t seed = 1; seed <= 120; ++seed) {
    const auto nl = small_random_netlist(4 + seed % 6, 20 + seed % 40, seed % 4, seed);
    rith::HeldInputs hold{{nl.inputs()[0], (seed & 1) != 0}};
    if (seed % 2 == 0) hold.emplace_back(nl.inputs()[1], (seed & 2) != 0);
    const auto fl = rith::build_fault_list(nl, false);
    const auto testable = brute_force_testable(nl, fl, hold);
    rith::Podem podem(nl, seed % 3 != 0, hold);
    rith::SatTestGenerator sat(nl, hold);
    rith::PodemConfig cfg;
    cfg.backtrack_limit = 0;
    cfg.learning = seed % 3 != 0;
    for (std::size_t i = 0; i < fl.faults.size(); ++i) {
      for (int engine = 0; engine < 2; ++engine) {
        const auto r = engine == 0 ? podem.generate(fl.faults[i], cfg) : sat.generate(fl.faults[i]);
        const bool ok = testable[i] ? r.outcome == rith::AtpgOutcome::Detected : r.outcome == rith::AtpgOutcome::Redundant;
        bool held_ok = true, detects = true;
        if (r.outcome == rith::AtpgOutcome::Detected) {
          for (std::size_t k = 0; k < hold.size(); ++k) held_ok = held_ok && r.cube[k] == (hold[k].second ? 1 : 0);
          detects = cube_detects(nl, fl.faults[i], r.cube, 0x5555555555555555ULL);
        }
        CHECK(ok && held_ok && detects);
        if (!(ok && held_ok && detects)) {
          std::cerr << "  seed " << seed << ": " << rith::describe(nl, fl.faults[i]) << " with "
                    << (engine ? "SAT" : "PODEM") << ": " << rith::to_string(r.outcome) << ", testable " << testable[i]
                    << ", held " << held_ok << ", detects " << detects << "\n";
          return;
        }
      }
    }
  }
  // The flow puts the held values in every pattern, random ones included.
  const auto nl = load("c17.bench");
  rith::AtpgConfig cfg;
  cfg.hold = {{nl.gate(nl.inputs()[0]).name, true}};
  const auto r = rith::run_atpg(nl, cfg);
  CHECK(r.errors.empty() && r.aborted == 0 && !r.patterns.empty());
  for (const auto& p : r.patterns) CHECK(p[0] == 1);
  cfg.hold = {{"no_such_input", true}};
  CHECK_THROWS(rith::run_atpg(nl, cfg), "cannot hold");
}

// Whether some completion of cube c (its X bits filled any way) detects f.
static bool testable_within(const rith::Netlist& nl, const rith::Fault& f, const rith::TestCube& c) {
  const std::size_t pis = nl.inputs().size(), nfl = nl.flops().size(), n = pis + nfl;
  rith::FaultList one;
  one.faults = {f};
  one.weight = {1};
  rith::FaultSimulator sim(nl, one, 1);
  for (std::uint64_t base = 0; base < (std::uint64_t{1} << n); base += 64) {
    std::vector<rith::Word> pi(pis, 0), st(nfl, 0);
    const std::uint64_t left = (std::uint64_t{1} << n) - base;
    rith::Word valid = left >= 64 ? rith::kAllOnes : (rith::Word{1} << left) - 1;
    for (std::uint64_t k = 0; k < 64 && base + k < (std::uint64_t{1} << n); ++k)
      for (std::size_t i = 0; i < n; ++i) {
        const bool v = (base + k) >> i & 1;
        if (v) (i < pis ? pi[i] : st[i - pis]) |= rith::Word{1} << k;
        if (c[i] >= 0 && (c[i] == 1) != v) valid &= ~(rith::Word{1} << k);  // not a completion of c
      }
    sim.simulate_block(pi, st, 0);
    if (sim.detect_mask(f) & valid) return true;
  }
  return false;
}

TEST(podem_extends_a_fixed_cube) {
  // Dynamic compaction asks PODEM for a test inside another test's X bits.
  // With a complete search, it must find one exactly when some completion of
  // the cube detects the fault; the result keeps every fixed bit and still
  // detects the first fault. Failing is Aborted, never Redundant.
  for (std::uint64_t seed = 1; seed <= 80; ++seed) {
    const auto nl = small_random_netlist(4 + seed % 6, 20 + seed % 40, seed % 4, seed);
    const auto fl = rith::build_fault_list(nl, false);
    rith::Podem podem(nl, seed % 3 != 0);
    rith::PodemConfig cfg;
    cfg.backtrack_limit = 0;
    cfg.learning = seed % 3 != 0;
    std::size_t checked = 0;
    for (std::size_t a = 0; a < fl.faults.size() && checked < 40; a += 3) {
      const auto first = podem.generate(fl.faults[a], cfg);
      if (first.outcome != rith::AtpgOutcome::Detected) continue;
      for (std::size_t b = (a * 7 + seed) % fl.faults.size(), n = 0; n < 4; ++n, b = (b + 5) % fl.faults.size()) {
        ++checked;
        rith::PodemConfig fc = cfg;
        fc.fixed = &first.cube;
        const auto r = podem.generate(fl.faults[b], fc);
        const bool possible = testable_within(nl, fl.faults[b], first.cube);
        bool ok = r.outcome == (possible ? rith::AtpgOutcome::Detected : rith::AtpgOutcome::Aborted);
        if (ok && r.outcome == rith::AtpgOutcome::Detected) {
          for (std::size_t i = 0; i < first.cube.size(); ++i)
            if (first.cube[i] >= 0) ok = ok && r.cube[i] == first.cube[i];
          for (std::uint64_t fill : {std::uint64_t{0}, ~std::uint64_t{0}, std::uint64_t{0x5555555555555555}})
            ok = ok && cube_detects(nl, fl.faults[a], r.cube, fill) && cube_detects(nl, fl.faults[b], r.cube, fill);
        }
        CHECK(ok);
        if (!ok) {
          std::cerr << "  seed " << seed << ": " << rith::describe(nl, fl.faults[b]) << " inside the test for "
                    << rith::describe(nl, fl.faults[a]) << ": " << rith::to_string(r.outcome) << ", possible "
                    << possible << "\n";
          return;
        }
      }
    }
  }
}

TEST(dynamic_compaction_keeps_coverage) {
  // Merging must never lose a fault, and every fault it adds to a test is
  // checked by the flow's own fault simulation (r.errors).
  std::size_t with = 0, without = 0;
  for (std::uint64_t seed = 1; seed <= 60; ++seed) {
    const auto nl = small_random_netlist(6 + seed % 6, 40 + seed % 40, seed % 4, seed);
    rith::AtpgConfig cfg;
    cfg.random_patterns = 0;
    cfg.seed = seed;
    cfg.merge_tries = 0;
    const auto plain = rith::run_atpg(nl, cfg);
    cfg.merge_tries = 1000;
    const auto merged = rith::run_atpg(nl, cfg);
    const bool ok = plain.errors.empty() && merged.errors.empty() && merged.detected == plain.detected &&
                    merged.redundant == plain.redundant && merged.aborted == 0;
    CHECK(ok);
    if (!ok) {
      std::cerr << "  seed " << seed << ": detected " << plain.detected << " vs " << merged.detected << ", errors "
                << merged.errors.size() << "\n";
      return;
    }
    with += merged.patterns.size();
    without += plain.patterns.size();
  }
  CHECK(with < without);
  // On a benchmark, the final pattern set re-simulated from scratch detects
  // every fault the run reports.
  const auto nl = load("s27.bench");
  rith::AtpgConfig cfg;
  cfg.random_patterns = 0;
  const auto r = rith::run_atpg(nl, cfg);
  CHECK(r.errors.empty() && r.merged > 0 && r.detected == r.faults);
}

// Detected uncollapsed faults over every source assignment (n small), using
// each collapsed fault's weight.
static std::size_t exhaustive_detected_weight(const rith::Netlist& nl, const rith::FaultList& fl) {
  const std::size_t pis = nl.inputs().size(), nfl = nl.flops().size(), n = pis + nfl;
  rith::FaultSimulator sim(nl, fl, 1);
  for (std::uint64_t base = 0; base < (std::uint64_t{1} << n); base += 64) {
    std::vector<rith::Word> pi(pis, 0), st(nfl, 0);
    for (std::uint64_t k = 0; k < 64 && base + k < (std::uint64_t{1} << n); ++k)
      for (std::size_t i = 0; i < n; ++i)
        if ((base + k) >> i & 1) (i < pis ? pi[i] : st[i - pis]) |= rith::Word{1} << k;
    const std::uint64_t left = (std::uint64_t{1} << n) - base;
    sim.simulate_block(pi, st, left >= 64 ? rith::kAllOnes : (rith::Word{1} << left) - 1);
  }
  return sim.detected_weight();
}

TEST(pin_fault_list_counts_pins) {
  // c17: 5 input ports, 6 NAND2 cells (an output and two input pins each),
  // 2 output ports: 25 pins, 50 faults.
  const auto c17 = load("c17.bench");
  const auto fl = rith::build_pin_fault_list(c17, rith::gate_pins(c17), false);
  CHECK(fl.uncollapsed == 50 && fl.faults.size() <= 50);
  std::size_t sum = 0;
  for (auto w : fl.weight) sum += w;
  CHECK(sum == 50);
  // Collapsing is sound: the weighted collapsed list detects exactly as many
  // pin faults as the uncollapsed one, over every input assignment.
  for (std::uint64_t seed = 1; seed <= 60; ++seed) {
    const auto nl = small_random_netlist(4 + seed % 6, 20 + seed % 40, seed % 4, seed);
    const auto pins = rith::gate_pins(nl);
    const auto all = rith::build_pin_fault_list(nl, pins, false);
    const auto col = rith::build_pin_fault_list(nl, pins, true);
    std::size_t wsum = 0;
    for (auto w : col.weight) wsum += w;
    const bool ok = col.uncollapsed == all.uncollapsed && wsum == col.uncollapsed && col.faults.size() <= all.faults.size() &&
                    exhaustive_detected_weight(nl, all) == exhaustive_detected_weight(nl, col) &&
                    col.tied == all.tied && col.unused == all.unused;
    CHECK(ok);
    if (!ok) {
      std::cerr << "  seed " << seed << ": " << all.uncollapsed << " pin faults, collapsed weight " << wsum << "\n";
      return;
    }
  }
}

TEST(tied_pin_faults_are_tested) {
  // A pin tied to 0 stuck at 1 is a real defect (the tie-off broken): it gets
  // a fault, and PODEM and SAT must agree with brute force on it. Stuck at the
  // tied value is untestable and counted as tied.
  std::size_t tie_faults = 0;
  for (std::uint64_t seed = 1; seed <= 120; ++seed) {
    const auto nl = small_random_netlist(4 + seed % 6, 20 + seed % 40, seed % 4, seed);
    const auto pins = rith::gate_pins(nl);
    const auto fl = rith::build_pin_fault_list(nl, pins, false);
    const auto testable = brute_force_testable(nl, fl);
    rith::Podem podem(nl, seed % 2 == 0);
    rith::SatTestGenerator sat(nl);
    rith::PodemConfig cfg;
    cfg.backtrack_limit = 0;
    cfg.learning = seed % 2 == 0;
    for (std::size_t i = 0; i < fl.faults.size(); ++i) {
      const auto& f = fl.faults[i];
      const rith::GateId site = f.pin < 0 ? f.gate : nl.fanins(f.gate)[static_cast<std::size_t>(f.pin)];
      const auto t = nl.gate(site).type;
      if (t != rith::GateType::Const0 && t != rith::GateType::Const1) continue;
      ++tie_faults;
      CHECK(f.stuck_at_one == (t == rith::GateType::Const0));
      for (int engine = 0; engine < 2; ++engine) {
        const auto r = engine ? sat.generate(f) : podem.generate(f, cfg);
        bool ok = r.outcome == (testable[i] ? rith::AtpgOutcome::Detected : rith::AtpgOutcome::Redundant);
        if (ok && testable[i]) ok = cube_detects(nl, f, r.cube, 0x5555555555555555ULL);
        CHECK(ok);
        if (!ok) {
          std::cerr << "  seed " << seed << ": " << rith::describe(nl, f) << " with " << (engine ? "SAT" : "PODEM")
                    << ": " << rith::to_string(r.outcome) << ", testable " << testable[i] << "\n";
          return;
        }
      }
    }
    // The flow on the pin list: no internal errors, nothing aborted.
    rith::AtpgConfig ac;
    ac.pins = &pins;
    const auto r = rith::run_atpg(nl, ac);
    CHECK(r.errors.empty() && r.aborted == 0);
  }
  CHECK(tie_faults > 20);
}

TEST(library_cell_pins) {
  // Every pin of every cell (and every port) appears once; pins the function
  // reads twice get a buffer; clocks, async resets and tie-offs are set aside.
  const auto lib = tiny_lib();
  auto d = design_file("dc_style.v");
  rith::insert_scan(d, lib);
  const auto e = rith::elaborate(d, &lib);
  const auto& nl = e.netlist;
  std::map<std::string, rith::CellPin> by_name;
  for (const auto& p : e.cell_pins) CHECK(by_name.emplace(p.name, p).second);
  std::size_t expected = 0;
  for (const auto& inst : d.instances)
    for (const auto& c : inst.conns) expected += c.net != rith::kNoNet;
  for (const auto& p : d.ports) expected += d.port_bits(p).size();
  CHECK(e.cell_pins.size() == expected);
  // MUX2 Z = (S & B) | (A & !S): S is read twice, so it has a buffer.
  const auto& s = by_name.at("U6/S");
  CHECK(s.gate != rith::kNoGate && nl.gate(s.gate).type == rith::GateType::Buf && nl.gate(s.gate).name == "U6/S");
  CHECK(nl.find("U6/A") == rith::kNoGate);  // read once: no buffer
  CHECK(by_name.at("U6/A").gate != rith::kNoGate && by_name.at("U6/A").pin >= 0);
  CHECK(by_name.at("cnt_reg[1]/CK").clock_of != rith::kNoGate);
  CHECK(by_name.at("cnt_reg[1]/RN").gate != rith::kNoGate);  // the asynchronous clear is modelled
  CHECK(by_name.at("clk").clock_of != rith::kNoGate);
  // B of U6 is tied to logic 1 through a tie cell.
  const auto fl = rith::build_pin_fault_list(nl, e.cell_pins);
  CHECK(fl.tied >= 2 && fl.unmodeled == 0 && fl.clock_pins.size() >= 3);
  // Pin faults on a scan flop's SE and SI pins exist and are single sites.
  CHECK(by_name.at("cnt_reg[0]/SE").gate != rith::kNoGate);
  // The flow on the pin list: every reported detection is real.
  rith::AtpgConfig cfg;
  cfg.pins = &e.cell_pins;
  cfg.hold = {{"rst_n", true}};
  const auto r = rith::run_atpg(nl, cfg);
  CHECK(r.errors.empty() && r.aborted == 0 && r.uncollapsed == fl.uncollapsed);
  std::vector<char> on_chain(nl.size(), 1);
  const auto c = rith::classify_faults(nl, r, cfg, {}, on_chain);
  CHECK(c.total() == fl.uncollapsed + fl.tied + fl.unused + fl.unmodeled + 2 * fl.clock_pins.size());
  CHECK(c.di == 2 * fl.clock_pins.size() && c.nd == fl.unmodeled);
}

TEST(fault_classes_split_redundant_and_held) {
  // y = a OR (a AND b): faults proved redundant with no held input are UD.
  // z = c AND d with c held at 0: d's faults are untestable only because of
  // the hold, so they are AU, and they stay in the test coverage denominator.
  const auto nl = bench_str("INPUT(a)\nINPUT(b)\nINPUT(c)\nINPUT(d)\nOUTPUT(y)\nOUTPUT(z)\nt = AND(a, b)\ny = OR(a, t)\nz = AND(c, d)\n");
  const auto pins = rith::gate_pins(nl);
  rith::AtpgConfig cfg;
  cfg.pins = &pins;
  const auto free_run = rith::run_atpg(nl, cfg);
  const auto f = rith::classify_faults(nl, free_run, cfg);
  CHECK(f.au == 0 && f.ud > 0 && f.nd == 0 && f.ds + f.ud == f.total());
  cfg.hold = {{"c", false}};
  const auto held = rith::run_atpg(nl, cfg);
  const auto h = rith::classify_faults(nl, held, cfg);
  CHECK(h.ud == f.ud && h.au > 0 && h.total() == f.total());
  CHECK(h.test_coverage() < 1.0 && f.test_coverage() == 1.0);
}

TEST(learned_implications_are_true) {
  check_learned_implications(load("c17.bench"), "c17");
  check_learned_implications(load("s27.bench"), "s27");
  std::size_t total = 0;
  for (std::uint64_t seed = 1; seed <= 150; ++seed) {
    const auto nl = small_random_netlist(4 + seed % 6, 20 + seed % 40, seed % 4, seed);
    total += rith::Podem(nl, true).learned();
    const std::string what = "random circuit seed " + std::to_string(seed);
    const int before = g_failures;
    check_learned_implications(nl, what.c_str());
    if (g_failures != before) return;
  }
  CHECK(total > 100);  // the check is not vacuous
}

TEST(podem_decides_only_on_inputs_and_traces) {
  const auto nl = load("c17.bench");
  rith::Podem podem(nl, false);
  rith::PodemConfig cfg;
  cfg.trace = true;
  cfg.learning = false;
  const auto fl = rith::build_fault_list(nl, false);
  for (const auto& f : fl.faults) {
    const auto r = podem.generate(f, cfg);
    CHECK(r.outcome == rith::AtpgOutcome::Detected);  // c17 has no redundant faults
    CHECK(!r.trace.empty() && r.trace.front() == "fault " + rith::describe(nl, f) && r.trace.back() == "detected");
    for (const auto& line : r.trace)
      if (line.rfind("backtrace -> ", 0) == 0) {
        const auto name = line.substr(13, line.find('=') - 13);
        CHECK(nl.gate(nl.find(name)).type == rith::GateType::Input);
      }
    CHECK(r.cube.size() == nl.inputs().size());
  }
}

TEST(atpg_flow_on_benchmarks) {
  for (const char* f : {"c17.bench", "s27.bench"}) {
    const auto nl = load(f);
    const auto r = rith::run_atpg(nl);
    CHECK(r.errors.empty());
    CHECK(r.aborted == 0 && r.redundant == 0 && r.detected == r.faults);
    CHECK(r.efficiency() == 1.0);
    // Re-simulating the final pattern set independently detects every fault.
    rith::FaultSimulator sim(nl, rith::build_fault_list(nl), 1);
    const std::size_t pis = nl.inputs().size(), nfl = nl.flops().size();
    std::vector<rith::Word> pi(pis, 0), st(nfl, 0);
    CHECK(!r.patterns.empty() && r.patterns.size() <= 64);
    for (std::size_t k = 0; k < r.patterns.size(); ++k)
      for (std::size_t i = 0; i < pis + nfl; ++i)
        if (r.patterns[k][i] == 1) (i < pis ? pi[i] : st[i - pis]) |= rith::Word{1} << k;
    sim.simulate_block(pi, st, (rith::Word{1} << r.patterns.size()) - 1);
    CHECK(sim.detected() == r.faults);
  }
  // With no random phase, PODEM alone must reach the same result, and the
  // redundant faults of a OR (a AND b) are proved, not aborted.
  const auto red = bench_str("INPUT(a)\nINPUT(b)\nOUTPUT(y)\nt = AND(a, b)\ny = OR(a, t)\n");
  rith::AtpgConfig cfg;
  cfg.random_patterns = 0;
  const auto r = rith::run_atpg(red, cfg);
  CHECK(r.errors.empty() && r.redundant == 2 && r.aborted == 0 && r.efficiency() == 1.0 && r.coverage() < 1.0);
}

// ---------------------------------------------------------------------------
// SAT solver
// ---------------------------------------------------------------------------
TEST(sat_solver_matches_brute_force) {
  std::mt19937_64 rng(42);
  std::size_t sat = 0, unsat = 0;
  for (int t = 0; t < 3000; ++t) {
    const std::uint32_t nv = 3 + rng() % 12;
    const std::size_t nc = nv * (2 + rng() % 4) + rng() % 5;
    std::vector<std::vector<rith::SatLit>> cls;
    for (std::size_t c = 0; c < nc; ++c) {
      std::vector<rith::SatLit> cl;
      const std::size_t len = 1 + rng() % 4;
      for (std::size_t k = 0; k < len; ++k) cl.push_back(static_cast<rith::SatLit>(2 * (rng() % nv) + (rng() & 1)));
      cls.push_back(cl);
    }
    auto holds = [&](std::uint64_t a) {
      for (const auto& cl : cls) {
        bool any = false;
        for (auto l : cl) any |= ((a >> rith::sat_var(l) & 1) != 0) != ((l & 1) != 0);
        if (!any) return false;
      }
      return true;
    };
    bool brute = false;
    for (std::uint64_t a = 0; a < (std::uint64_t{1} << nv) && !brute; ++a) brute = holds(a);
    rith::SatSolver s;
    for (std::uint32_t v = 0; v < nv; ++v) s.new_var();
    for (const auto& cl : cls) s.add_clause(cl);
    const auto r = s.solve();
    CHECK((r == rith::SatResult::Sat) == brute);
    CHECK(r != rith::SatResult::Unknown);
    if (r == rith::SatResult::Sat) {
      std::uint64_t a = 0;
      for (std::uint32_t v = 0; v < nv; ++v) a |= std::uint64_t{s.model_value(v)} << v;
      CHECK(holds(a));
      ++sat;
    } else {
      ++unsat;
    }
    if (g_failures) return;
  }
  CHECK(sat > 300 && unsat > 300);  // both answers are exercised
}

TEST(sat_solver_pigeonhole_is_unsat) {
  // 7 pigeons in 6 holes: a classic hard UNSAT instance that needs real learning.
  const int P = 7, H = 6;
  rith::SatSolver s;
  auto var = [&](int p, int h) { return static_cast<std::uint32_t>(p * H + h); };
  for (int i = 0; i < P * H; ++i) s.new_var();
  for (int p = 0; p < P; ++p) {
    std::vector<rith::SatLit> cl;
    for (int h = 0; h < H; ++h) cl.push_back(rith::sat_pos(var(p, h)));
    s.add_clause(cl);
  }
  for (int h = 0; h < H; ++h)
    for (int a = 0; a < P; ++a)
      for (int b = a + 1; b < P; ++b) s.add_clause({rith::sat_neg(var(a, h)), rith::sat_neg(var(b, h))});
  CHECK(s.solve() == rith::SatResult::Unsat);
  rith::SatSolver t;  // with a tiny budget the answer is Unknown, not wrong
  for (int i = 0; i < P * H; ++i) t.new_var();
  for (int p = 0; p < P; ++p) {
    std::vector<rith::SatLit> cl;
    for (int h = 0; h < H; ++h) cl.push_back(rith::sat_pos(var(p, h)));
    t.add_clause(cl);
  }
  for (int h = 0; h < H; ++h)
    for (int a = 0; a < P; ++a)
      for (int b = a + 1; b < P; ++b) t.add_clause({rith::sat_neg(var(a, h)), rith::sat_neg(var(b, h))});
  CHECK(t.solve(5) == rith::SatResult::Unknown);
}

// ---------------------------------------------------------------------------
// Netlists from other tools: lockup latches, existing chains, mission-mode equivalence
// ---------------------------------------------------------------------------
TEST(latch_is_transparent) {
  const auto lib = tiny_lib();
  std::istringstream in("module m(input d, input g, output q); DLH_X1 l (.D(d), .G(g), .Q(q)); endmodule");
  const auto nl = rith::read_verilog(in, "<t>", &lib);
  CHECK(nl.flops().empty());
  CHECK(nl.warnings.size() == 1 && nl.warnings[0].find("transparent") != std::string::npos);
  const std::vector<rith::Word> pi = {0x00ff00ff00ff00ffULL, 0x0f0f0f0f0f0f0f0fULL};
  const auto v = rith::simulate(nl, pi, {});
  const rith::Word d = pi[nl.inputs()[0] == nl.find("d") ? 0 : 1];
  CHECK(v[nl.outputs()[0].second] == d);
}

TEST(scan_restitch_reusing_the_scan_enable) {
  // Restitching an already scanned design into a different order, keeping
  // its scan enable port: mission mode must hold that port off in both.
  const auto lib = tiny_lib();
  auto d = design_file("dc_style.v");
  rith::insert_scan(d, lib);
  const auto before = rith::elaborate(d, &lib);
  rith::ScanConfig cfg;
  cfg.chains = 2;
  cfg.si_prefix = "si_b";
  cfg.so_prefix = "so_b";
  const auto r = rith::insert_scan(d, lib, cfg);  // reuses test_se
  CHECK(r.restitched == 3);
  const auto after = rith::elaborate(d, &lib);
  const auto m = rith::verify_mission_mode(before, after, r);
  CHECK(m.ok);
  if (!m.ok) std::cerr << "  " << m.message << "\n";
}

TEST(scan_taps_the_output_already_in_use) {
  // Only QN is connected: stitch through QN (inverted) rather than adding a net on Q.
  const auto lib = tiny_lib();
  auto d = design_str(
      "module m(clk, a, y); input clk, a; output y; wire n1;\n"
      "  DFF_X1 r ( .D(a), .CK(clk), .QN(n1) );\n  INV_X1 u ( .A(n1), .ZN(y) );\nendmodule\n");
  const auto nets = d.net_count();
  const auto r = rith::insert_scan(d, lib);
  CHECK(r.chains.size() == 1 && r.chains[0].cells[0].out_pin == "QN" && r.chains[0].inverted());
  CHECK(d.net_count() == nets + 3);  // test_se, test_si1, test_so1 only
}

TEST(trace_existing_chains) {
  const auto lib = tiny_lib();
  auto d = design_file("scan_domains.v");
  {
    rith::TraceConfig cfg;
    cfg.se_port = "test_se";
    CHECK_THROWS(rith::trace_scan_chains(rith::elaborate(d, &lib).netlist, cfg), "not an input");
  }
  const auto r = rith::insert_scan(d, lib);
  const auto after = rith::elaborate(d, &lib);
  rith::TraceConfig cfg;
  cfg.se_port = r.se_port;
  const auto t = rith::trace_scan_chains(after.netlist, cfg);
  CHECK(t.chains.size() == r.chains.size() && t.broken.empty());
  CHECK(t.off_chain.size() == 2);  // the gated-clock flop and the one with no scan version
  for (const auto& want : r.chains) {
    const rith::TracedChain* got = nullptr;
    for (const auto& c : t.chains)
      if (c.si_port == want.si_port) got = &c;
    CHECK(got && got->so_port == want.so_port && got->cells.size() == want.cells.size());
    if (!got || got->cells.size() != want.cells.size()) continue;
    CHECK(got->so_inverted == want.inverted());
    for (std::size_t i = 0; i < want.cells.size(); ++i)
      CHECK(got->cells[i].flop == after.flop_of_instance[want.cells[i].instance]);
  }
  // With scan enable off no scan-in reaches a flop (functional shift paths, like a -> r1 -> r2, still show).
  cfg.se_active_high = false;
  for (const auto& c : rith::trace_scan_chains(after.netlist, cfg).chains) CHECK(c.si_port.rfind("test_si", 0) != 0);
}

TEST(equivalence_with_tied_and_ignored_ports) {
  const auto lib = tiny_lib();
  auto d = design_file("dc_style.v");
  const auto before = rith::elaborate(d, &lib).netlist;
  rith::insert_scan(d, lib);
  const auto after = rith::elaborate(d, &lib).netlist;
  CHECK_THROWS(rith::compare_by_simulation(before, after), "exists only in the second");
  rith::EquivalenceOptions opt;
  opt.ignore = {"test_si1", "test_so1"};
  CHECK_THROWS(rith::compare_by_simulation(before, after, opt), "test_se");
  opt.tie["test_se"] = true;  // shift mode: differs
  CHECK(!rith::compare_by_simulation(before, after, opt).equivalent);
  opt.tie["test_se"] = false;  // the old scan cell still shifts through se
  CHECK(!rith::compare_by_simulation(before, after, opt).equivalent);
  opt.tie["se"] = false;  // mission mode: the same
  CHECK(rith::compare_by_simulation(before, after, opt).equivalent);
}

// ---------------------------------------------------------------------------
// STIL patterns, checked by running them on the netlist like a tester would
// ---------------------------------------------------------------------------
namespace {

// A small STIL interpreter for the subset rith writes: signal groups,
// procedures and macros with C, V and Shift, Call with parameters. Each V is
// one tester cycle: inputs take their waveform values, outputs with L or H are
// compared before the clock edge, then flops whose clock got P capture.
struct StilRun {
  std::size_t compares = 0, mismatches = 0;
  std::string first_mismatch;
  std::vector<std::vector<bool>> loaded;  // flop values after each load_unload
};

struct StilTok {
  char kind;  // 's' string, 'w' word, 'q' 'single quoted', or the punctuation itself
  std::string text;
};

std::vector<StilTok> stil_tokens(const std::string& t) {
  std::vector<StilTok> v;
  for (std::size_t i = 0; i < t.size();) {
    const char c = t[i];
    if (std::isspace(static_cast<unsigned char>(c))) { ++i; continue; }
    if (c == '"') {
      std::string s;
      for (++i; t[i] != '"'; ++i) s += t[i] == '\\' ? t[++i] : t[i];
      ++i;
      v.push_back({'s', s});
    } else if (c == '\'') {
      const auto e = t.find('\'', i + 1);
      v.push_back({'q', t.substr(i + 1, e - i - 1)});
      i = e + 1;
    } else if (c == '{' && t.compare(i, 2, "{*") == 0) {
      i = t.find("*}", i) + 2;  // annotation
    } else if (std::string("{};=:+!").find(c) != std::string::npos) {
      v.push_back({c, std::string(1, c)});
      ++i;
    } else {
      std::string w;
      while (i < t.size() && !std::isspace(static_cast<unsigned char>(t[i])) &&
             std::string("{};=:\"'").find(t[i]) == std::string::npos)
        w += t[i++];
      v.push_back({'w', w});
    }
  }
  return v;
}

struct StilStmt {
  std::string op;  // C, V, Shift, Call, Macro
  std::string name;
  std::vector<std::pair<std::string, std::string>> assigns;
  std::vector<StilStmt> body;  // Shift
};

struct StilParser {
  std::vector<StilTok> t;
  std::size_t i = 0;
  std::map<std::string, std::vector<std::string>> groups;
  std::map<std::string, std::vector<StilStmt>> procs;
  std::vector<StilStmt> pattern;

  void skip_block() {  // at '{'
    int depth = 0;
    do {
      if (t[i].kind == '{') ++depth;
      if (t[i].kind == '}') --depth;
      ++i;
    } while (depth > 0);
  }
  std::vector<std::pair<std::string, std::string>> assigns() {  // at '{'
    std::vector<std::pair<std::string, std::string>> a;
    ++i;
    while (t[i].kind != '}') {
      const std::string sig = t[i].text;
      i += 2;  // name =
      a.emplace_back(sig, t[i].text);
      i += 2;  // value ;
    }
    ++i;
    return a;
  }
  std::vector<StilStmt> stmts() {  // at '{'
    std::vector<StilStmt> v;
    ++i;
    while (t[i].kind != '}') {
      if (t[i].kind == 's' && t[i + 1].kind == ':') { i += 2; continue; }  // label
      const std::string w = t[i].text;
      if (w == "W") { i += 3; continue; }
      if (w == "C" || w == "V" || w == "F") { ++i; v.push_back({w, "", assigns(), {}}); continue; }
      if (w == "Shift") { ++i; v.push_back({w, "", {}, stmts()}); continue; }
      if (w == "Macro") { v.push_back({w, t[i + 1].text, {}, {}}); i += 3; continue; }
      if (w == "Call") {
        StilStmt c{w, t[i + 1].text, {}, {}};
        i += 2;
        if (t[i].kind == '{') c.assigns = assigns(); else ++i;
        v.push_back(c);
        continue;
      }
      throw std::runtime_error("STIL test parser: unexpected '" + w + "'");
    }
    ++i;
    return v;
  }
  void parse() {
    while (i < t.size()) {
      const std::string w = t[i].text;
      if (w == "SignalGroups") {
        i += 2;
        while (t[i].kind != '}') {
          const std::string g = t[i].text;
          std::vector<std::string> names;
          for (const auto& x : stil_tokens(t[i + 2].text)) if (x.kind == 's') names.push_back(x.text);
          groups[g] = names;
          i += 3;
          if (t[i].kind == '{') skip_block(); else ++i;
        }
        ++i;
      } else if (w == "Procedures" || w == "MacroDefs") {
        i += 2;
        while (t[i].kind != '}') {
          const std::string name = t[i].text;
          ++i;
          procs[name] = stmts();
        }
        ++i;
      } else if (w == "Pattern") {
        i += 2;
        pattern = stmts();
      } else if (t[i].kind == '{') {
        skip_block();
      } else {
        ++i;
      }
    }
  }
};

// Simulation with one stuck-at fault injected (none if f is null).
std::vector<rith::Word> simulate_faulty(const rith::Netlist& nl, const std::vector<rith::Word>& pi,
                                        const std::vector<rith::Word>& st, const rith::Fault* f) {
  if (!f) return rith::simulate(nl, pi, st);
  std::vector<rith::Word> v(nl.size(), 0);
  const rith::Word stuck = f->stuck_at_one ? rith::kAllOnes : 0;
  for (std::size_t i = 0; i < nl.inputs().size(); ++i) v[nl.inputs()[i]] = pi[i];
  for (std::size_t i = 0; i < nl.flops().size(); ++i) v[nl.flops()[i]] = st[i];
  for (rith::GateId g : nl.topo_order()) {
    const auto t = nl.gate(g).type;
    if (t != rith::GateType::Input && t != rith::GateType::Dff) {
      const auto fi = nl.fanins(g);
      v[g] = rith::eval_gate(t, fi.size(), [&](std::size_t i) {
        return f->gate == g && f->pin == static_cast<std::int32_t>(i) ? stuck : v[fi[i]];
      });
    }
    if (f->gate == g && f->pin < 0) v[g] = stuck;
  }
  return v;
}

// power_up >= 0 gives flop i the power-up value of its bit i, else the seed picks it.
StilRun run_stil(const rith::Netlist& nl, const std::string& text, std::uint64_t seed,
                 const rith::Fault* fault = nullptr, std::int64_t power_up = -1) {
  StilParser p;
  p.t = stil_tokens(text);
  p.parse();
  std::map<std::string, char> wfc;
  std::mt19937_64 rng(seed);
  std::vector<rith::Word> st(nl.flops().size());
  for (std::size_t i = 0; i < st.size(); ++i)  // power-up state: unknown
    st[i] = power_up >= 0 ? (power_up >> i & 1) : (rng() & 1);
  StilRun run;
  auto clock_of = [&](rith::GateId ff) {
    rith::GateId c = nl.gate(ff).clock;
    while (nl.gate(c).type != rith::GateType::Input) c = nl.fanins(c)[0];
    return nl.gate(c).name;
  };
  auto members = [&](const std::string& n) { return p.groups.count(n) ? p.groups[n] : std::vector<std::string>{n}; };
  using Params = std::vector<std::pair<std::string, std::string>>;
  auto param = [](const Params& ps, const std::string& n) -> const std::string* {
    for (const auto& [k, v] : ps) if (k == n) return &v;
    return nullptr;
  };
  auto cycle = [&] {
    std::vector<rith::Word> pi;
    for (rith::GateId g : nl.inputs()) {
      const char c = wfc.count(nl.gate(g).name) ? wfc[nl.gate(g).name] : '?';
      if (c != '0' && c != '1' && c != 'P') throw std::runtime_error("input " + nl.gate(g).name + " not set");
      pi.push_back(c == '1');
    }
    auto val = simulate_faulty(nl, pi, st, fault);
    // Asynchronous clears and presets act at once, before anything is measured.
    for (bool changed = true; changed;) {
      changed = false;
      for (std::size_t i = 0; i < nl.flops().size(); ++i) {
        const auto& g = nl.gate(nl.flops()[i]);
        rith::Word x = st[i];
        if (g.async_preset != rith::kNoGate && (val[g.async_preset] & 1)) x = 1;
        if (g.async_clear != rith::kNoGate && (val[g.async_clear] & 1)) x = 0;
        if (x != st[i]) st[i] = x, changed = true;
      }
      if (changed) val = simulate_faulty(nl, pi, st, fault);
    }
    for (const auto& [name, d] : nl.outputs()) {
      const char c = wfc.count(name) ? wfc[name] : 'X';
      if (c != 'L' && c != 'H') continue;
      ++run.compares;
      if ((c == 'H') != bool(val[d] & 1) && run.mismatches++ == 0)
        run.first_mismatch = name + " expected " + c + " at compare " + std::to_string(run.compares);
    }
    std::vector<rith::Word> next = st;
    for (std::size_t i = 0; i < nl.flops().size(); ++i)
      if (wfc[clock_of(nl.flops()[i])] == 'P') {
        const bool d_fault = fault && fault->gate == nl.flops()[i] && fault->pin == 0;
        next[i] = d_fault ? fault->stuck_at_one : val[nl.fanins(nl.flops()[i])[0]] & 1;
      }
    st = next;
  };
  std::function<void(const std::vector<StilStmt>&, const Params&, std::size_t)> exec =
      [&](const std::vector<StilStmt>& body, const Params& ps, std::size_t shift) {
        for (const auto& s : body) {
          if (s.op == "C" || s.op == "V" || s.op == "F") {
            for (const auto& [target, value] : s.assigns) {
              const auto m = members(target);
              for (std::size_t j = 0; j < m.size(); ++j) {
                char c = value[j];
                if (c == '#') {
                  if (const auto* g = param(ps, target)) c = (*g)[j];
                  else if (const auto* x = param(ps, m[j])) c = (*x)[shift];
                  else throw std::runtime_error("no data for " + m[j]);
                }
                wfc[m[j]] = c;
              }
            }
            if (s.op == "V") cycle();
          } else if (s.op == "Shift") {
            std::size_t n = 0;
            for (const auto& [k, v] : ps) n = std::max(n, v.size());
            for (std::size_t k = 0; k < n; ++k) exec(s.body, ps, k);
          } else if (s.op == "Macro" || s.op == "Call") {
            exec(p.procs.at(s.name), s.assigns, 0);
            if (s.name == "load_unload") {
              std::vector<bool> now;
              for (auto w : st) now.push_back(w & 1);
              run.loaded.push_back(now);
            }
          }
        }
      };
  exec(p.pattern, {}, 0);
  return run;
}

// ATPG on a scan netlist with scan enable held off, STIL out, then the STIL run
// cycle by cycle: every compare must pass and every load must leave exactly
// the pattern's flop values in the flops.
void check_stil_round_trip(const rith::Netlist& nl, const rith::TraceResult& tr, const rith::StilConfig& sc,
                           const char* what) {
  rith::AtpgConfig ac;
  ac.hold = sc.hold;
  ac.hold[sc.se_port] = !sc.se_active_high;
  const auto r = rith::run_atpg(nl, ac);
  CHECK(r.errors.empty() && r.aborted == 0 && !r.patterns.empty());
  std::ostringstream os;
  const auto sum = rith::write_stil_patterns(os, nl, tr, r.patterns, sc);
  CHECK(sum.patterns == r.patterns.size());
  const auto run = run_stil(nl, os.str(), 7);
  CHECK(run.mismatches == 0);
  if (run.mismatches) std::cerr << "  " << what << ": " << run.first_mismatch << "\n";
  CHECK(run.compares > r.patterns.size());
  // Two chain-test loads, the reset test's, the patterns, the last unload.
  const std::size_t first = sc.resets.empty() ? 2 : 3;
  CHECK(run.loaded.size() == r.patterns.size() + first + 1);
  CHECK(sum.reset_test == !sc.resets.empty());
  // After the second flush load, cell k of a chain holds bit L-1-k of the
  // inverted stream (1100...), inverted again where the path to it inverts.
  std::size_t longest = 0;
  for (const auto& c : tr.chains) longest = std::max(longest, c.cells.size());
  std::vector<std::size_t> flop_pos(nl.size());
  for (std::size_t i = 0; i < nl.flops().size(); ++i) flop_pos[nl.flops()[i]] = i;
  for (const auto& c : tr.chains)
    for (std::size_t k = 0; k < c.cells.size(); ++k) {
      const bool want = (((longest - 1 - k) % 4) < 2) != c.cells[k].inverted;
      CHECK(run.loaded.size() > 1 && run.loaded[1][flop_pos[c.cells[k].flop]] == want);
    }
  const std::size_t pis = nl.inputs().size();
  for (std::size_t k = 0; k < r.patterns.size() && k + first < run.loaded.size(); ++k)
    for (std::size_t i = 0; i < nl.flops().size(); ++i) {
      const bool ok = run.loaded[k + first][i] == (r.patterns[k][pis + i] == 1);
      CHECK(ok);
      if (!ok) {
        std::cerr << "  " << what << ": pattern " << k << " loads the wrong value into "
                  << nl.gate(nl.flops()[i]).name << "\n";
        return;
      }
    }
  // Chain-test credit: every fault it claims must make the real STIL fail on
  // the netlist with that fault, whatever the power-up state.
  std::vector<rith::Fault> left;
  for (std::size_t i = 0; i < r.faults; ++i)
    if (r.status[i] != rith::AtpgOutcome::Detected) left.push_back(r.fault_list.faults[i]);
  const auto credit = rith::chain_test_detects(nl, tr, sc, left);
  std::size_t credited = 0;
  for (std::size_t i = 0; i < left.size(); ++i) {
    if (!credit[i]) continue;
    ++credited;
    for (std::uint64_t seed : {1, 2, 3}) {
      const bool caught = run_stil(nl, os.str(), seed, &left[i]).mismatches > 0;
      CHECK(caught);
      if (!caught) {
        std::cerr << "  " << what << ": chain test claims " << rith::describe(nl, left[i]) << " but misses it\n";
        return;
      }
    }
  }
  CHECK(credited > 0);  // scan-path faults exist in every test netlist
  // Whole-file credit: a superset of the chain test's, and every fault it
  // claims fails the real STIL too, for every power-up state. Checked on the
  // uncollapsed faults the capture patterns miss plus each scan enable branch.
  std::vector<rith::Fault> more = left;
  const rith::GateId se_g = nl.find(sc.se_port);
  std::set<rith::GateId> async_g;
  for (rith::GateId ff : nl.flops())
    for (rith::GateId c : {nl.gate(ff).async_clear, nl.gate(ff).async_preset})
      if (c != rith::kNoGate) async_g.insert(c);
  std::size_t async_faults = 0;
  for (const auto& f : rith::build_fault_list(nl, false).faults)
    if ((f.pin >= 0 && nl.fanins(f.gate)[static_cast<std::size_t>(f.pin)] == se_g) || async_g.count(f.gate))
      more.push_back(f), async_faults += async_g.count(f.gate);
  const auto whole = rith::stil_detects(nl, tr, sc, r.patterns, more);
  std::size_t whole_n = 0, whole_extra = 0;
  for (std::size_t i = 0; i < more.size(); ++i) {
    if (i < left.size()) CHECK(!credit[i] || whole[i]);
    if (!whole[i]) continue;
    ++whole_n;
    if (i >= left.size() || !credit[i]) ++whole_extra;
    // Every power-up state on these small netlists (the claim is for all of them).
    const std::int64_t states = std::int64_t{1} << nl.flops().size();
    CHECK(nl.flops().size() <= 12);
    for (std::int64_t pu = 0; pu < states; ++pu) {
      const bool caught = run_stil(nl, os.str(), 1, &more[i], pu).mismatches > 0;
      CHECK(caught);
      if (!caught) {
        std::cerr << "  " << what << ": whole-file simulation claims " << rith::describe(nl, more[i]) << " but misses it\n";
        return;
      }
    }
  }
  // Every fault on a clear or preset is found: stuck on by the chain test or
  // the capture patterns, stuck off by the reset test.
  if (!sc.resets.empty()) {
    std::size_t async_found = 0;
    for (std::size_t i = left.size(); i < more.size(); ++i) async_found += async_g.count(more[i].gate) && whole[i];
    CHECK(async_faults > 0 && async_found == async_faults);
    for (std::size_t i = left.size(); i < more.size(); ++i)
      if (async_g.count(more[i].gate) && !whole[i])
        std::cerr << "  " << what << ": not found: " << rith::describe(nl, more[i]) << "\n";
  }
  std::cerr << "  " << what << ": whole-file simulation detects " << whole_n << " of " << more.size() << " ("
            << whole_extra << " beyond the chain test)\n";
  // And every fault the capture patterns detect really fails the STIL.
  for (std::size_t i = 0; i < r.faults; i += 3)
    if (r.status[i] == rith::AtpgOutcome::Detected) CHECK(run_stil(nl, os.str(), 5, &r.fault_list.faults[i]).mismatches > 0);
  std::cerr << "  " << what << ": " << left.size() << " faults not detected in capture, chain test detects "
            << credited << "\n";
  // The check can fail: flip one expected value.
  std::string bad = os.str();
  const auto at = bad.find("\"_po\" = ", bad.find("Call \"capture_"));
  const auto pos = bad.find_first_of("LH", at + 8);
  bad[pos] = bad[pos] == 'L' ? 'H' : 'L';
  CHECK(run_stil(nl, bad, 7).mismatches == 1);
}

// Two chains in Yosys cells: an inversion inside chain 1, an inverting scan-out
// on chain 2, chains of different lengths, a tie-off and a held test-mode pin.
const char* kScanYosys = R"(
module sc(clk, se, si1, si2, a, b, tm, so1, so2, y);
  input clk, se, si1, si2, a, b, tm;
  output so1, so2, y;
  wire q0, q1, q2, q3, d0, d1, d2, d3, m0, m1, m2, m3, nq0, t2, k1, nq3, ty;
  assign k1 = 1'h1;
  \$_XOR_ x0 (.A(a), .B(q2), .Y(d0));
  \$_MUX_ s0 (.A(d0), .B(si1), .S(se), .Y(m0));
  \$_DFF_P_ f0 (.C(clk), .D(m0), .Q(q0));
  \$_NOT_ n0 (.A(q0), .Y(nq0));
  \$_AND_ x1 (.A(q0), .B(b), .Y(d1));
  \$_MUX_ s1 (.A(d1), .B(nq0), .S(se), .Y(m1));
  \$_DFF_P_ f1 (.C(clk), .D(m1), .Q(q1));
  \$_OR_ x2a (.A(q1), .B(a), .Y(t2));
  \$_AND_ x2 (.A(t2), .B(tm), .Y(d2));
  \$_MUX_ s2 (.A(d2), .B(q1), .S(se), .Y(m2));
  \$_DFF_P_ f2 (.C(clk), .D(m2), .Q(q2));
  \$_XOR_ x3 (.A(q0), .B(k1), .Y(d3));
  \$_MUX_ s3 (.A(d3), .B(si2), .S(se), .Y(m3));
  \$_DFF_P_ f3 (.C(clk), .D(m3), .Q(q3));
  \$_NOT_ n3 (.A(q3), .Y(nq3));
  \$_AND_ xy (.A(q1), .B(tm), .Y(ty));
  \$_OR_ oy (.A(ty), .B(b), .Y(y));
  assign so1 = q2;
  assign so2 = nq3;
endmodule
)";

}  // namespace

// A scan cell that holds its value unless an enable is on, like a DC register
// with a load enable. With its scan enable stuck at 0 it keeps an unknown
// power-up value while shifting: three-valued simulation alone cannot credit
// that, splitting the unknown cell into both values can.
static const char* const kHoldCell = R"(
module hold(clk, se, si, a, b, so, y);
  input clk, se, si, a, b;
  output so, y;
  wire q0, q1, q2, d0, d1, d2, m0, m1, m2, e;
  \$_XOR_ x0 (.A(a), .B(q2), .Y(d0));
  \$_MUX_ s0 (.A(d0), .B(si), .S(se), .Y(m0));
  \$_DFF_P_ f0 (.C(clk), .D(m0), .Q(q0));
  \$_AND_ en (.A(q0), .B(q2), .Y(e));
  \$_MUX_ h1 (.A(q1), .B(a), .S(e), .Y(d1));
  \$_MUX_ s1 (.A(d1), .B(q0), .S(se), .Y(m1));
  \$_DFF_P_ f1 (.C(clk), .D(m1), .Q(q1));
  \$_OR_ x2 (.A(q1), .B(b), .Y(d2));
  \$_MUX_ s2 (.A(d2), .B(q1), .S(se), .Y(m2));
  \$_DFF_P_ f2 (.C(clk), .D(m2), .Q(q2));
  \$_AND_ xy (.A(q1), .B(a), .Y(y));
  assign so = q2;
endmodule
)";

TEST(stil_credits_a_trapped_unknown_value) {
  const auto nl = verilog_str(kHoldCell);
  rith::TraceConfig tc;
  tc.se_port = "se";
  const auto tr = rith::trace_scan_chains(nl, tc);
  CHECK(tr.chains.size() == 1 && tr.chains[0].cells.size() == 3);
  rith::StilConfig sc;
  sc.se_port = "se";
  check_stil_round_trip(nl, tr, sc, "hold cell");  // every credit fails the file from all 8 power-ups
  rith::AtpgConfig ac;
  ac.hold[sc.se_port] = false;
  const auto r = rith::run_atpg(nl, ac);
  std::ostringstream os;
  rith::write_stil_patterns(os, nl, tr, r.patterns, sc);
  // f1's scan enable pin stuck at 0: f1 holds whatever it powered up with.
  const rith::Fault f{nl.find("m1"), 0, false};
  CHECK(rith::stil_detects(nl, tr, sc, r.patterns, {f})[0] == 1);
  for (std::int64_t pu = 0; pu < 8; ++pu) CHECK(run_stil(nl, os.str(), 1, &f, pu).mismatches > 0);
}

TEST(stil_patterns_run_on_the_netlist) {
  {
    const auto nl = verilog_str(kScanYosys);
    rith::TraceConfig tc;
    tc.se_port = "se";
    tc.tie = {{"tm", true}};
    const auto tr = rith::trace_scan_chains(nl, tc);
    CHECK(tr.chains.size() == 2 && tr.off_chain.empty() && tr.broken.empty());
    rith::StilConfig sc;
    sc.se_port = "se";
    sc.hold = {{"tm", true}};
    check_stil_round_trip(nl, tr, sc, "yosys scan netlist");
    std::ostringstream os;
    rith::write_stil_patterns(os, nl, tr, {}, sc);
    CHECK(os.str().find("ScanInversion 1;") != std::string::npos);  // chain 2
    // TetraMAX refuses a protocol without Z and N on inputs (V4 errors).
    CHECK(os.str().find("\"_pi\" { 01ZN { '0ns' D/U/Z/N; } }") != std::string::npos);
    CHECK(os.str().find("\"_po\" { LHTX { '0ns' X; '40ns' L/H/T/X; } }") != std::string::npos);
    // TetraMAX's procedure names and clock handling.
    CHECK(os.str().find("\"capture_clk\" {") != std::string::npos);
    CHECK(os.str().find("\"_pi\" = '\"clk\" + ") != std::string::npos);
    // The Verilog testbench applies the program the STIL file holds: one
    // load_unload per STIL load, one capture per STIL capture.
    {
      const auto prog = rith::scan_program(nl, tr, {}, sc);
      std::ostringstream tb;
      rith::TestbenchConfig tc2;
      tc2.module = "dut_mod";
      const auto sum = rith::write_verilog_testbench(tb, nl, tr, {}, sc, tc2);
      CHECK(sum.chains == 2 && sum.tester_cycles == prog.summary.tester_cycles);
      auto count = [](const std::string& text, const std::string& what) {
        std::size_t n = 0;
        for (auto p = text.find(what); p != std::string::npos; p = text.find(what, p + 1)) ++n;
        return n;
      };
      std::size_t loads = 0;
      for (const auto& st : prog.steps) loads += st.kind == rith::ScanStep::Load;
      CHECK(loads == count(os.str(), "Call \"load_unload\"") && loads == count(tb.str(), "    load_unload;\n"));
      CHECK(count(tb.str(), "    capture(") == prog.steps.size() - loads);
      CHECK(tb.str().find("module dut_mod_rith_tb;") != std::string::npos);
      CHECK(tb.str().find("  dut_mod dut (") != std::string::npos);
      CHECK(tb.str().find("chain_only") != std::string::npos);
      // A port the netlist does not have is refused.
      tc2.ports = {{"nope", true, false, 0, 0}};
      std::ostringstream bad;
      CHECK_THROWS(rith::write_verilog_testbench(bad, nl, tr, {}, sc, tc2), "is not a port");
    }
  }
  {
    // A library netlist through rith's own scan insertion, two chains.
    const auto lib = tiny_lib();
    auto d = design_file("dc_style.v");
    rith::ScanConfig cfg;
    cfg.chains = 2;
    const auto ins = rith::insert_scan(d, lib, cfg);
    const auto el = rith::elaborate(d, &lib);
    rith::TraceConfig tc;
    tc.se_port = ins.se_port;
    const auto tr = rith::trace_scan_chains(el.netlist, tc);
    CHECK(tr.chains.size() == 2 && tr.off_chain.empty());
    rith::StilConfig sc;
    sc.se_port = ins.se_port;
    sc.hold = {{"rst_n", true}};
    sc.resets = rith::async_inputs(el.netlist);
    CHECK((sc.resets == std::map<std::string, bool>{{"rst_n", true}}));
    check_stil_round_trip(el.netlist, tr, sc, "dc_style with 2 chains");
    // Without the reset test, rst_n stuck off goes unseen.
    sc.resets.clear();
    check_stil_round_trip(el.netlist, tr, sc, "dc_style with 2 chains, no reset test");
  }
  {
    // Not full scan, or falling-edge flops: refused.
    const auto lib = tiny_lib();
    auto d = design_file("scan_domains.v");
    const auto ins = rith::insert_scan(d, lib);
    const auto el = rith::elaborate(d, &lib);
    rith::TraceConfig tc;
    tc.se_port = ins.se_port;
    auto tr = rith::trace_scan_chains(el.netlist, tc);
    rith::StilConfig sc;
    sc.se_port = ins.se_port;
    std::ostringstream os;
    CHECK_THROWS(rith::write_stil_patterns(os, el.netlist, tr, {}, sc), "on no scan chain");
    tr.off_chain.clear();
    CHECK_THROWS(rith::write_stil_patterns(os, el.netlist, tr, {}, sc), "falling");
  }
}

// ---- the command line (rith_cli) ----
namespace {

struct CliRun {
  int code = 0;
  std::string out, err;
};
CliRun cli(const std::vector<std::string>& args) {
  std::ostringstream o, e;
  CliRun r;
  r.code = rith::cli::main(args, o, e);
  r.out = o.str();
  r.err = e.str();
  return r;
}
bool has(const std::string& text, const std::string& needle) { return text.find(needle) != std::string::npos; }

std::filesystem::path fresh_dir(const std::string& name) {
  const auto d = std::filesystem::temp_directory_path() / ("rith_test_" + name);
  std::filesystem::remove_all(d);
  std::filesystem::create_directories(d);
  return d;
}
std::string slurp(const std::filesystem::path& p) {
  std::ifstream f(p);
  std::ostringstream ss;
  ss << f.rdbuf();
  return ss.str();
}

}  // namespace

TEST(cli_options_go_anywhere) {
  const std::string lib = kData + "/tiny.lib", v = kData + "/dc_style.v";
  const auto before = cli({"--lib", lib, "stats", v});
  const auto after = cli({"stats", v, "--lib", lib});
  const auto eq = cli({"stats", "--lib=" + lib, v});
  CHECK(before.code == 0 && after.code == 0 && eq.code == 0);
  CHECK(before.out == after.out && before.out == eq.out);
  CHECK(has(before.out, "design   counter_dc"));
  // Old positional block count of equiv still works, and so does --blocks.
  const auto e1 = cli({"equiv", kData + "/c17.bench", kData + "/c17.bench", "4"});
  CHECK(e1.code == 0 && has(e1.out, "in 256 random patterns"));
  const auto e2 = cli({"equiv", kData + "/c17.bench", kData + "/c17.bench", "--blocks", "4"});
  CHECK(e2.out == e1.out);
  // Given twice, the last value wins.
  const auto t = cli({"testability", kData + "/c17.bench", "--top", "1", "--top", "2"});
  CHECK(has(t.out, "2 hardest nets"));
}

TEST(cli_usage_errors_are_clear) {
  const std::string c17 = kData + "/c17.bench";
  auto r = cli({"tpi", c17, "--pionts", "3"});
  CHECK(r.code == 2 && has(r.err, "unknown option '--pionts'") && has(r.err, "did you mean --points?"));
  r = cli({"tpi", c17, "--points", "many"});
  CHECK(r.code == 2 && has(r.err, "--points expects a whole number, got 'many'"));
  r = cli({"tpi", c17, "--points"});
  CHECK(r.code == 2 && has(r.err, "--points needs a value"));
  r = cli({"atpgg", c17});
  CHECK(r.code == 2 && has(r.err, "did you mean atpg?"));
  r = cli({"stats"});
  CHECK(r.code == 2 && has(r.err, "needs <netlist>"));
  r = cli({"stats", c17, c17});
  CHECK(r.code == 2 && has(r.err, "unexpected argument"));
  r = cli({"atpg", c17, "--tie", "x"});
  CHECK(r.code == 2 && has(r.err, "NAME=0 or NAME=1"));
  r = cli({"stats", kData + "/no_such_file.bench"});
  CHECK(r.code == 1 && has(r.err, "error:"));
  CHECK(cli({}).code == 2);
  CHECK(cli({"--frobnicate"}).code == 2);
  CHECK(cli({"--var", "a=1", "stats", c17}).code == 2);  // --var is for scripts
  r = cli({"atpg", c17, "--faults", "cells"});
  CHECK(r.code == 2 && has(r.err, "--faults must be nets, pins or a plugin's fault list"));
}

TEST(cli_atpg_pin_faults) {
  const auto r = cli({"atpg", kData + "/c17.bench", "--faults", "pins"});
  CHECK(r.code == 0 && has(r.out, "50 on cell pins and ports") && has(r.out, "classes       DS 50, DI 0, UD 0, AU 0, ND 0") &&
        has(r.out, "test coverage 100.00%"));
}

TEST(cli_help_covers_every_command_and_option) {
  const auto top = cli({"--help"});
  CHECK(top.code == 0);
  for (const auto& c : rith::cli::commands()) {
    CHECK(has(top.out, "  " + c.name + " "));
    const auto h = cli({c.name, "--help"});
    const auto h2 = cli({"help", c.name});
    CHECK(h.code == 0 && h.out == h2.out && has(h.out, "usage: rith " + c.name));
    for (const auto& o : c.options) {
      CHECK(has(h.out, "  " + o.name));
      if (!has(h.out, "  " + o.name)) std::cerr << "  " << c.name << " help misses " << o.name << "\n";
    }
  }
  CHECK(has(cli({"run", "--help"}).out, "--chains"));  // flow steps add their options
  CHECK(cli({"--version"}).out == "rith " + rith::cli::version() + "\n");
}

TEST(json_values_round_trip) {
  using rith::cli::Json;
  Json j;
  j["name"] = "a \"quoted\"\nline\t\x01";
  j["n"] = std::size_t{42};
  j["x"] = 0.125;
  j["neg"] = -7;
  j["ok"] = true;
  j["none"] = Json();
  j["list"].push_back(1);
  j["list"].push_back("two");
  j["empty"] = Json::object();
  j["nested"]["deep"]["k"] = false;
  for (int indent : {0, 2}) {
    const Json back = Json::parse(j.dump(indent));
    CHECK(back.dump() == j.dump());
    CHECK(back.find("name")->as_string() == j.find("name")->as_string());
    CHECK(back.find("n")->as_int() == 42 && back.find("x")->as_number() == 0.125);
    CHECK(back.find("neg")->as_int() == -7 && back.find("ok")->as_bool());
    CHECK(back.find("list")->size() == 2 && back.find("list")->at(1).as_string() == "two");
  }
  CHECK(j.items().front().first == "name");  // insertion order kept
  CHECK_THROWS(Json::parse("{\"a\": }"), "json:");
  CHECK_THROWS(Json::parse("[1, 2] x"), "trailing");
}

TEST(cli_json_report_matches_the_library) {
  const auto r = cli({"atpg", kData + "/s27.bench", "--json", "-"});
  CHECK(r.code == 0);
  const auto j = rith::cli::Json::parse(r.out);  // nothing but the JSON on stdout
  const auto lib = rith::run_atpg(load("s27.bench"));
  const auto* res = j.find("result");
  CHECK(res && j.find("command")->as_string() == "atpg" && j.find("exit_code")->as_int() == 0);
  CHECK(res && res->find("detected")->as_int() == static_cast<long long>(lib.detected));
  CHECK(res && res->find("patterns")->as_int() == static_cast<long long>(lib.patterns.size()));
  CHECK(res && std::abs(res->find("coverage_pct")->as_number() - 100 * lib.coverage()) < 1e-6);
  // To a file, with the normal text still printed.
  const auto dir = fresh_dir("json");
  const auto f = (dir / "fs.json").string();
  const auto r2 = cli({"faultsim", kData + "/c17.bench", "--json", f, "--show-undetected", "5"});
  CHECK(r2.code == 0 && has(r2.out, "coverage      100.00%") && has(r2.out, "wrote " + f));
  const auto j2 = rith::cli::Json::parse(slurp(f));
  CHECK(j2.find("result")->find("coverage_uncollapsed_pct")->as_number() == 100);
  // A failing command still writes its report, with the error.
  const auto f3 = (dir / "bad.json").string();
  CHECK(cli({"stats", kData + "/missing.bench", "--json", f3}).code == 1);
  const auto j3 = rith::cli::Json::parse(slurp(f3));
  CHECK(j3.find("exit_code")->as_int() == 1 && j3.find("error"));
}

TEST(script_language) {
  std::ostringstream out, err;
  rith::cli::Session s(out, err);
  s.vars["given"] = "from --var";
  int code = s.run_script_text(
      "# comment\n"
      "set a hello ; set b \"$a world\"\n"
      "puts $b\n"
      "puts {no $substitution [here]}\n"
      "set long \\\n   continued\n"
      "puts \"${long}!\"\n"
      "puts $given\n"
      "foreach x {1 {2 3} 4} {\n  puts \"item $x\"\n}\n"
      "puts -nonewline tail\n",
      "t.tcl");
  CHECK(code == 0);
  CHECK(out.str() == "hello world\nno $substitution [here]\ncontinued!\nfrom --var\nitem 1\nitem 2 3\nitem 4\ntail");
  if (code) std::cerr << err.str();

  auto fails = [&](const std::string& text, const std::string& needle) {
    std::ostringstream o, e;
    rith::cli::Session t(o, e);
    const int c = t.run_script_text(text, "f.tcl");
    CHECK(c == 2 && has(e.str(), needle));
    if (!has(e.str(), needle)) std::cerr << "  got: " << e.str();
  };
  fails("puts ok\n\nputs $nope\n", "f.tcl:3: no such variable 'nope'");
  fails("puts {open\n", "missing close-brace");
  fails("puts [stats x]\n", "command substitution");
  fails("stast x\n", "did you mean stats?");
  fails("set\n", "usage: set");

  // rith commands run inside scripts; a failure stops the script with its line.
  std::ostringstream o2, e2;
  rith::cli::Session t2(o2, e2);
  code = t2.run_script_text("stats " + kData + "/c17.bench -q\nstats missing.bench\nputs unreached\n", "g.tcl");
  CHECK(code == 1 && has(e2.str(), "g.tcl:2: 'stats' failed") && !has(o2.str(), "unreached"));
  CHECK(t2.history.size() == 2);
  // --keep-going runs the rest and returns the first failure.
  std::ostringstream o3, e3;
  rith::cli::Session t3(o3, e3);
  t3.keep_going = true;
  code = t3.run_script_text("stats missing.bench\nputs reached\n", "h.tcl");
  CHECK(code == 1 && has(o3.str(), "reached"));
}

TEST(cli_script_file) {
  const auto dir = fresh_dir("script");
  {
    std::ofstream f(dir / "inner.tcl");
    f << "puts \"inner sees $design\"\n";
  }
  {
    std::ofstream f(dir / "flow.tcl");
    f << "read_liberty " << kData << "/tiny.lib\n"
      << "source inner.tcl\n"
      << "stats " << kData << "/dc_style.v\n"
      << "atpg " << kData << "/$design.bench -q --json " << (dir / "a.json").string() << "\n";
  }
  const auto all = (dir / "all.json").string();
  const auto r = cli({"-f", (dir / "flow.tcl").string(), "--var", "design=c17", "--json", all});
  CHECK(r.code == 0 && has(r.out, "inner sees c17") && has(r.out, "design   counter_dc"));
  if (r.code) std::cerr << r.err;
  const auto j = rith::cli::Json::parse(slurp(all));
  CHECK(j.find("commands")->size() == 2 && j.find("exit_code")->as_int() == 0);
  CHECK(rith::cli::Json::parse(slurp(dir / "a.json")).find("result")->find("coverage_pct")->as_number() == 100);
  CHECK(cli({"-f", (dir / "missing.tcl").string()}).code == 1);
}

TEST(cli_run_whole_flow_on_a_library_netlist) {
  const auto dir = fresh_dir("run");
  const auto r = cli({"run", kData + "/dc_style.v", "--lib", kData + "/tiny.lib", "--tie", "rst_n=1", "--chains", "2",
                      "-o", dir.string(), "-q"});
  CHECK(r.code == 0);
  if (r.code) std::cerr << r.err;
  for (const char* f : {"dc_style_scan.v", "dc_style_scan.spf", "dc_style_scan.def", "dc_style_tessent.dofile",
                        "dc_style_tessent.testproc", "dc_style_scan.rpt", "dc_style.stil", "dc_style.pat",
                        "dc_style_report.json"})
    CHECK(std::filesystem::exists(dir / f));
  const auto j = rith::cli::Json::parse(slurp(dir / "dc_style_report.json"));
  const auto* steps = j.find("steps");
  CHECK(j.find("ok")->as_bool() && steps);
  CHECK(steps->find("scan")->find("mission_mode_ok")->as_bool() && steps->find("scan")->find("shift_ok")->as_bool());
  CHECK(steps->find("scan")->find("chains")->size() == 2);
  CHECK(steps->find("atpg")->find("aborted")->as_int() == 0 && steps->find("atpg")->find("stil"));
  // The STIL file, run cycle by cycle on the scan netlist the flow wrote, passes.
  const auto lib = tiny_lib();
  const auto el = rith::elaborate(rith::read_verilog_design_file((dir / "dc_style_scan.v").string()), &lib);
  const auto run = run_stil(el.netlist, slurp(dir / "dc_style.stil"), 3);
  CHECK(run.mismatches == 0 && run.compares > 0);
  // The scan netlist still does the original job with scan enable off (and the
  // old scan enable of the cell that already was a scan cell held off too).
  const auto e = cli({"equiv", kData + "/dc_style.v", (dir / "dc_style_scan.v").string(), "--lib",
                      kData + "/tiny.lib", "--tie", "test_se=0", "--tie", "se=0", "--ignore", "test_si1", "--ignore", "test_si2",
                      "--ignore", "test_so1", "--ignore", "test_so2", "--ignore", "test_se"});
  CHECK(e.code == 0);
  if (e.code) std::cerr << e.out << e.err;
}

TEST(cli_run_on_a_bench_netlist) {
  const auto dir = fresh_dir("run_bench");
  const auto r = cli({"run", kData + "/s27.bench", "--points", "2", "-o", dir.string()});
  CHECK(r.code == 0 && has(r.out, "== tpi ==") && has(r.out, "skipped: scan insertion needs"));
  CHECK(std::filesystem::exists(dir / "s27.pat") && !std::filesystem::exists(dir / "s27.stil"));
  const auto j = rith::cli::Json::parse(slurp(dir / "s27_report.json"));
  CHECK(j.find("steps")->find("scan")->find("skipped"));
  // A --tie on a pin the design does not have fails before any step runs.
  const auto tie = cli({"run", kData + "/s27.bench", "--tie", "RSTB=1", "-o", dir.string()});
  CHECK(tie.code == 2 && has(tie.err, "has no input named 'RSTB'") && !has(tie.out, "== tpi =="));
  auto bad = cli({"run", kData + "/s27.bench", "--steps", "tpi,magic", "-o", dir.string()});
  CHECK(bad.code == 2 && has(bad.err, "unknown flow step 'magic'"));
  // A new step plugs in by name, gets its options in `run`, and sees the flow state.
  rith::cli::register_flow_step({"count", "counts gates", {{"--count-label", "TEXT", "label", "", false, {}}},
                                 [](rith::cli::Session& s, rith::cli::FlowState& st) {
                                   st.steps["count"]["gates"] = st.netlist.size();
                                   s.print("%s %zu\n", st.args->text("--count-label", "gates").c_str(),
                                           st.netlist.size());
                                 }});
  const auto c = cli({"run", kData + "/s27.bench", "--steps", "count", "--count-label", "n", "-o", dir.string()});
  CHECK(c.code == 0 && has(c.out, "n 17"));
  CHECK(has(cli({"help", "run"}).out, "--count-label"));
}

TEST(cli_shell_keeps_going_and_reads_multi_line_commands) {
  std::ostringstream out, err;
  rith::cli::Session s(out, err);
  std::istringstream in("set c " + kData + "/c17.bench\n"
                        "stats missing.bench\n"            // fails; the shell goes on
                        "foreach k {1 2} {\n  puts \"k=$k\"\n}\n"
                        "stats $c \\\n  -q\n"
                        "help stats\n"
                        "exit 3\n"
                        "puts unreached\n");
  const int code = s.run_shell(in, false);
  CHECK(code == 3);
  CHECK(has(out.str(), "k=1\nk=2\n") && has(out.str(), "usage: rith stats") && !has(out.str(), "unreached"));
  CHECK(has(err.str(), "error:"));
  CHECK(s.history.size() == 2);
  std::istringstream open("puts {x\n");
  rith::cli::Session t(out, err);
  CHECK(t.run_shell(open, false) == 2);
}

TEST(cli_session_loaded_design) {
  const auto dir = fresh_dir("session");
  std::ostringstream out, err;
  rith::cli::Session s(out, err);
  // Without a loaded design, tpi / scan / atpg need a file, and session commands say what to do.
  CHECK(s.run_command({"atpg"}) == 2 && has(err.str(), "or a design loaded with 'load'"));
  CHECK(s.run_command({"coverage"}) == 2 && has(err.str(), "no design loaded"));
  const std::string script = "load " + kData + "/dc_style.v --lib " + kData + "/tiny.lib\n" +
                             "checkpoint base\n"
                             "scan -chains 2 -q\n"        // EDA-style single-dash options work too
                             "atpg --tie rst_n=1 -q\n"
                             "coverage\n"
                             "faults redundant\n"
                             "restore base\n"
                             "scan --chains 1 -q\n"
                             "atpg --tie rst_n=1 -q\n"
                             "compare\n"
                             "restore base\n"
                             "scan --chains 2 -q\n"
                             "atpg --tie rst_n=1 -q\n"
                             "save " + dir.string() + "\n";
  const int code = s.run_script_text(script, "session.tcl");
  CHECK(code == 0);
  if (code) std::cerr << err.str();
  CHECK(has(out.str(), "with the chain test") && has(out.str(), "dc_style > scan 1 chains"));
  CHECK(s.runs.size() == 3);
  CHECK(s.runs[0].find("chains")->as_int() == 2 && s.runs[1].find("chains")->as_int() == 1);
  CHECK(s.runs[0].find("coverage_pct")->as_number() == s.runs[2].find("coverage_pct")->as_number());  // same state
  // The saved STIL runs on the saved netlist.
  const auto lib = tiny_lib();
  const auto el = rith::elaborate(rith::read_verilog_design_file((dir / "dc_style.v").string()), &lib);
  const auto run = run_stil(el.netlist, slurp(dir / "dc_style.stil"), 5);
  CHECK(run.mismatches == 0 && run.compares > 0);
  CHECK(std::filesystem::exists(dir / "dc_style_scan.spf") && std::filesystem::exists(dir / "dc_style_runs.json"));
  // A file option on the loaded design points to save; a wrong checkpoint name is refused.
  std::ostringstream o2, e2;
  rith::cli::Session t(o2, e2);
  CHECK(t.run_script_text("load " + kData + "/s27.bench\natpg -o x.pat\n", "x.tcl") == 2);
  CHECK(has(e2.str(), "use 'save DIR'"));
  CHECK(t.run_script_text("restore nope\n", "y.tcl") == 2);
  // why: status, SCOAP and the PODEM trace of one fault.
  CHECK(t.run_script_text("atpg -q\nwhy \"G17 SA0\"\n", "z.tcl") == 0);
  CHECK(has(o2.str(), "fault         G17 SA0 (last atpg: detected)") && has(o2.str(), "decisions"));
}

// ---------------------------------------------------------------------------
// Plugins
// ---------------------------------------------------------------------------
namespace {

// A circuit with random-pattern-resistant faults: a 12-input AND whose output
// only reaches the output through an OR with another input.
std::string hard_bench(const std::filesystem::path& dir) {
  std::string b;
  for (int i = 0; i < 12; ++i) b += "INPUT(a" + std::to_string(i) + ")\n";
  b += "INPUT(b)\nOUTPUT(y)\nOUTPUT(z)\n";
  b += "w = AND(a0, a1, a2, a3, a4, a5, a6, a7, a8, a9, a10, a11)\n";
  b += "x = NOT(w)\ny = OR(x, b)\nz = XOR(a0, b)\n";
  const auto p = dir / "hard.bench";
  std::ofstream(p) << b;
  return p.string();
}

// Observe points on the first K nets a method may use (a deliberately simple method).
std::vector<rith::TestPoint> first_k(const rith::plugin::TpiRequest& req, rith::plugin::Context& ctx) {
  std::vector<rith::TestPoint> v;
  const auto skip = static_cast<std::size_t>(ctx.params.integer("skip", 0));
  std::size_t seen = 0;
  for (rith::GateId g = 0; g < req.netlist->size() && v.size() < req.max_points; ++g)
    if (req.may_use(g) && seen++ >= skip) v.push_back({g, rith::TpKind::Observe});
  (*ctx.report)["skipped"] = skip;
  ctx.print("first-k: done");
  return v;
}

void test_plugin_init(rith::plugin::Registry& r) {
  r.add_tpi_method({"test-first-k", "observe the first nets", "", {{"skip", "N", "nets to skip", "0"}}, first_k});
  r.add_tpi_method({"test-on-input", "a broken method: a point on an input", "", {},
                    [](const rith::plugin::TpiRequest& req, rith::plugin::Context&) {
                      return std::vector<rith::TestPoint>{{req.netlist->inputs()[0], rith::TpKind::Observe}};
                    }});
  r.add_atpg_heuristic({"test-reverse", "reverse list order", "", {},
                        [](const rith::Netlist&, const rith::FaultList& fl, const std::vector<char>&,
                           rith::plugin::Context&) {
                          std::vector<std::size_t> o(fl.faults.size());
                          for (std::size_t i = 0; i < o.size(); ++i) o[i] = o.size() - 1 - i;
                          return o;
                        },
                        nullptr});
  rith::cli::FlowStep step;
  step.name = "test-step";
  step.summary = "says hello";
  step.run = [](rith::cli::Session& s, rith::cli::FlowState& st) {
    s.print("hello from a plugin step\n");
    st.steps["test-step"]["said"] = "hello";
  };
  r.add_flow_step(std::move(step));
}

void ensure_test_plugin() {
  static bool done = false;
  if (done) return;
  done = true;
  static const rith::plugin::Descriptor d{rith::plugin::kApiVersion, RITH_PLUGIN_ABI, "test-plugin", "1.0",
                                          "methods for the tests", test_plugin_init};
  rith::plugin::load_static(d);
}

}  // namespace

TEST(plugin_params_and_registry_checks) {
  using rith::plugin::Params;
  const Params p({{"n", "12"}, {"x", "0.5"}, {"on", ""}, {"off", "no"}, {"bad", "1x"}});
  CHECK(p.integer("n", 0) == 12 && p.integer("missing", 7) == 7);
  CHECK(p.number("x", 0) == 0.5 && p.flag("on") && !p.flag("off") && p.flag("missing", true));
  CHECK(p.text("n") == "12" && p.text("missing", "d") == "d");
  CHECK_THROWS(p.integer("bad", 0), "expects a whole number");
  CHECK_THROWS(p.flag("n"), "expects 1/0");
  // Version and ABI are checked before anything else; names must be free.
  ensure_test_plugin();
  const rith::plugin::Descriptor old{rith::plugin::kApiVersion + 1, RITH_PLUGIN_ABI, "old", "1", "", test_plugin_init};
  CHECK_THROWS(rith::plugin::load_static(old), "plugin API version");
  const rith::plugin::Descriptor other{rith::plugin::kApiVersion, "some-other-lib", "other", "1", "", test_plugin_init};
  CHECK_THROWS(rith::plugin::load_static(other), "same compiler");
  const rith::plugin::Descriptor again{rith::plugin::kApiVersion, RITH_PLUGIN_ABI, "test-plugin", "1", "", test_plugin_init};
  CHECK_THROWS(rith::plugin::load_static(again), "already loaded");
  const rith::plugin::Descriptor clash{rith::plugin::kApiVersion, RITH_PLUGIN_ABI, "clash", "1", "",
                                       [](rith::plugin::Registry& r) {
                                         r.add_tpi_method({"greedy", "", "", {}, first_k});
                                       }};
  CHECK_THROWS(rith::plugin::load_static(clash), "tpi method greedy is already registered by built-in");
  const rith::plugin::Descriptor cmd{rith::plugin::kApiVersion, RITH_PLUGIN_ABI, "cmdclash", "1", "",
                                     [](rith::plugin::Registry& r) {
                                       rith::cli::CommandSpec c;
                                       c.name = "atpg";
                                       c.run = [](rith::cli::Session&, const rith::cli::Args&) { return 0; };
                                       r.add_command(c);
                                     }};
  CHECK_THROWS(rith::plugin::load_static(cmd), "command atpg already exists");
  CHECK(rith::plugin::find_tpi_method("greedy") && rith::plugin::owner_of("tpi method greedy") == "built-in");
  CHECK(rith::plugin::owner_of("tpi method test-first-k") == "test-plugin");
  CHECK_THROWS(rith::plugin::load(kData + "/c17.bench"), "c17.bench");  // not a shared library
  CHECK_THROWS(rith::plugin::load(kData + "/no_such.so"), "no such file");
}

TEST(plugin_tpi_method_runs_like_the_built_in_one) {
  ensure_test_plugin();
  const auto dir = fresh_dir("plugin_tpi");
  const std::string bench = hard_bench(dir), out = (dir / "tp.bench").string();
  auto r = cli({"tpi", bench, "--method", "test-first-k", "--points", "2", "--param", "skip=1", "-o", out,
                "--json", (dir / "r.json").string()});
  CHECK(r.code == 0 && has(r.out, "method test-first-k from test-plugin") && has(r.out, "first-k: done"));
  const auto j = rith::cli::Json::parse(slurp(dir / "r.json"));
  const auto& res = *j.find("result");
  CHECK(res.find("method")->as_string() == "test-first-k" && res.find("points")->size() == 2);
  CHECK(res.find("plugin")->find("skipped")->as_int() == 1 && res.find("params")->find("skip"));
  CHECK(res.find("expected_escapes_before") && res.find("coverage_after_pct"));
  // The netlist written has the two observe flops.
  const auto tp = rith::read_netlist_file(out);
  CHECK(tp.flops().size() == 2);
  // A bad point, an unknown method or parameter: clear errors.
  r = cli({"tpi", bench, "--method", "test-on-input"});
  CHECK(r.code == 1 && has(r.err, "not a net a test point can go on"));
  r = cli({"tpi", bench, "--method", "test-frist-k"});
  CHECK(r.code == 2 && has(r.err, "unknown tpi method") && has(r.err, "did you mean test-first-k?"));
  r = cli({"tpi", bench, "--method", "test-first-k", "--param", "skp=1"});
  CHECK(r.code == 2 && has(r.err, "unknown -param 'skp'") && has(r.err, "did you mean skip?"));
  r = cli({"tpi", bench, "--param", "refine-every=0", "--points", "1"});  // greedy's own params
  CHECK(r.code == 0 && has(r.out, "greedy on COP;"));
}

TEST(plugin_atpg_hooks_in_the_engine) {
  const auto nl = load("s27.bench");
  rith::AtpgConfig base;
  const auto ref = rith::run_atpg(nl, base);
  // Fault order: any order gives the same coverage; bad indices are ignored.
  rith::AtpgConfig rev = base;
  std::size_t calls = 0;
  rev.fault_order = [&](const rith::Netlist&, const rith::FaultList& fl, const std::vector<char>& det) {
    ++calls;
    CHECK(det.size() == fl.faults.size());
    std::vector<std::size_t> o = {999999, 0, 0};
    for (std::size_t i = fl.faults.size(); i-- > 0;) o.push_back(i);
    return o;
  };
  const auto r = rith::run_atpg(nl, rev);
  CHECK(calls == 1 && r.detected == ref.detected && r.errors.empty());
  // Seed patterns are fault-simulated first; useful ones are kept.
  rith::AtpgConfig seeded = base;
  const std::size_t width = nl.inputs().size() + nl.flops().size();
  seeded.seed_patterns = [&](const rith::Netlist&, const rith::FaultList&) {
    return std::vector<rith::TestCube>(3, rith::TestCube(width, -1));
  };
  const auto s = rith::run_atpg(nl, seeded);
  CHECK(s.seed_patterns_kept >= 1 && s.detected == ref.detected && s.errors.empty());
  seeded.seed_patterns = [&](const rith::Netlist&, const rith::FaultList&) {
    return std::vector<rith::TestCube>(1, rith::TestCube(width + 1, 0));
  };
  CHECK_THROWS(rith::run_atpg(nl, seeded), "seed pattern has");
  // A fault list of its own.
  rith::AtpgConfig own = base;
  own.fault_list = [](const rith::Netlist& n) {
    rith::FaultList fl;
    fl.faults.push_back({n.find("G17"), rith::Fault::kOutputPin, false});
    fl.weight = {1};
    fl.uncollapsed = 1;
    return fl;
  };
  const auto o = rith::run_atpg(nl, own);
  CHECK(o.faults == 1 && o.detected == 1 && o.patterns.size() == 1);
}

TEST(plugin_atpg_heuristic_and_flow_step_through_cli) {
  ensure_test_plugin();
  const std::string s27 = kData + "/s27.bench";
  auto r = cli({"atpg", s27, "--heuristic", "test-reverse"});
  CHECK(r.code == 0 && has(r.out, "heuristic     test-reverse from test-plugin") && has(r.out, "coverage      100.00%"));
  r = cli({"atpg", s27, "--heuristic", "nope"});
  CHECK(r.code == 2 && has(r.err, "unknown atpg heuristic 'nope'"));
  r = cli({"atpg", s27, "--heuristic", "test-reverse", "--param", "x=1"});
  CHECK(r.code == 2 && has(r.err, "unknown -param 'x'") && has(r.err, "it takes none"));
  // A plugin's flow step in `rith run`, and run-wide -param checking.
  const auto dir = fresh_dir("plugin_run");
  r = cli({"run", s27, "--steps", "test-step,atpg", "--heuristic", "test-reverse", "-o", dir.string()});
  CHECK(r.code == 0 && has(r.out, "hello from a plugin step"));
  CHECK(has(slurp(dir / "s27_report.json"), "\"said\": \"hello\""));
  r = cli({"run", s27, "--steps", "tpi,atpg", "--tpi-method", "test-first-k", "--param", "skip=1", "--points", "1",
           "-o", dir.string()});
  CHECK(r.code == 0 && has(r.out, "method test-first-k"));
  r = cli({"run", s27, "--steps", "tpi,atpg", "--param", "skip=1", "-o", dir.string()});
  CHECK(r.code == 2 && has(r.err, "unknown -param 'skip' for tpi method greedy"));
  // `plugins` lists built-in and plugin methods with their owners.
  r = cli({"plugins"});
  CHECK(r.code == 0 && has(r.out, "test-plugin") && has(r.out, "test-first-k") && has(r.out, "[built-in]") &&
        has(r.out, "-param skip=N"));
}

#ifdef RITH_EXAMPLE_PLUGIN
TEST(plugin_shared_library_example) {
  const std::string so = RITH_EXAMPLE_PLUGIN;
  const auto& info = rith::plugin::load(so);
  CHECK(info.name == "example" && !info.file.empty() && info.provides.size() == 5);
  CHECK(&rith::plugin::load(so) == &info);  // a second load is a no-op
  CHECK(rith::plugin::find_tpi_method("observe-cop") && rith::plugin::find_fault_list_method("stems"));
  const auto dir = fresh_dir("plugin_so");
  const std::string bench = hard_bench(dir);
  // --plugin before the command (already loaded here: a no-op), the plugin's own command.
  auto r = cli({"--plugin", so, "worst-observed", bench, "--top", "2"});
  CHECK(r.code == 0 && has(r.out, "obs"));
  r = cli({"atpg", bench, "--faults", "stems", "--heuristic", "hardest-first"});
  CHECK(r.code == 0 && has(r.out, "fault list stems from example") && has(r.out, "coverage      100.00%"));
  r = cli({"atpg", bench, "--heuristic", "weighted-random", "--param", "patterns=128", "--json", "-"});
  CHECK(r.code == 0 && has(r.out, "\"seed_patterns_kept\""));
  // The research loop: the same design, two TPI methods, one compare table.
  std::ostringstream out, err;
  rith::cli::Session s(out, err);
  const std::string script = "plugin " + so + "\n" + "load " + bench + "\n" +
                             "checkpoint base\n"
                             "tpi -points 2 -patterns 2000 -q\n"
                             "atpg -q\n"
                             "restore base\n"
                             "tpi -points 2 -patterns 2000 -method observe-cop -param min-gain=0 -q\n"
                             "atpg -heuristic hardest-first -q\n"
                             "compare\n";
  const int code = s.run_script_text(script, "plugins.tcl");
  CHECK(code == 0);
  if (code) std::cerr << err.str();
  CHECK(s.runs.size() == 2);
  if (s.runs.size() == 2) {
    CHECK(has(s.runs[0].find("state")->as_string(), "hard > tpi 1 points"));  // greedy stops when points stop helping
    CHECK(has(s.runs[1].find("state")->as_string(), "hard > tpi observe-cop 2 points > atpg heuristic hardest-first"));
  }
  CHECK(has(out.str(), "hard > tpi observe-cop 2 points > atpg heuristic hardest-first"));  // compare shows it all
}
#endif

// ---- SDC ----
TEST(sdc_reads_write_sdc_syntax) {
  std::istringstream in(R"(# comment \
   continued comment
set sdc_version 2.1
set CLK_PERIOD 8.0
set_units -time ns
create_clock [get_ports clk]  -period $CLK_PERIOD  -waveform {0 4}
create_clock -name "vclk" -period 10
create_clock -name fast -period 2 [get_pins pll/out]
set_case_analysis 1 [get_ports {rst_n}] ; set_case_analysis zero [get_ports test_mode]
set_case_analysis 0 [get_ports data[3]]
set_case_analysis 1 [get_ports "q1 q2"]
set_logic_one [get_ports tm2]
set_case_analysis rising [get_ports x]
set_case_analysis 0 [get_pins u1/A]
set_input_delay -clock clk 2 [get_ports {a b \
  c}]
set_load 0.1 [all_outputs]
set_false_path -from [get_ports rst_n]
frobnicate 1 2
)");
  const auto sdc = rith::read_sdc(in, "t.sdc");
  CHECK(sdc.time_unit == "ns");
  CHECK(sdc.clocks.size() == 3);
  CHECK(sdc.clocks[0].name == "clk" && sdc.clocks[0].period == 8.0 && sdc.clocks[0].waveform.size() == 2 &&
        sdc.clocks[0].waveform[1] == 4 && sdc.clocks[0].line == 6 && !sdc.clocks[0].on_pins);
  CHECK(sdc.clocks[1].name == "vclk" && sdc.clocks[1].sources.empty());
  CHECK(sdc.clocks[2].on_pins && sdc.clocks[2].sources[0] == "pll/out");
  CHECK(sdc.cases.size() == 7);  // "rising" is skipped
  CHECK(sdc.cases[0].object == "rst_n" && sdc.cases[0].value);
  CHECK(sdc.cases[1].object == "test_mode" && !sdc.cases[1].value && sdc.cases[1].line == 9);
  CHECK(sdc.cases[2].object == "data[3]");
  CHECK(sdc.cases[3].object == "q1" && sdc.cases[4].object == "q2");
  CHECK(sdc.cases[5].object == "tm2" && sdc.cases[5].value);
  CHECK(sdc.cases[6].object == "u1/A" && sdc.cases[6].pin);
  CHECK(sdc.timing_only.at("set_input_delay") == 1 && sdc.timing_only.at("set_load") == 1 &&
        sdc.timing_only.at("set_false_path") == 1);
  CHECK(sdc.unknown.at("frobnicate") == 1);
  bool warned_rise = false, warned_unknown = false;
  for (const auto& w : sdc.warnings) {
    warned_rise = warned_rise || has(w, "t.sdc:13: set_case_analysis rising");
    warned_unknown = warned_unknown || has(w, "rith does not know: frobnicate");
  }
  CHECK(warned_rise && warned_unknown);
}

TEST(sdc_syntax_errors_name_the_line) {
  std::istringstream a("create_clock -period 10 [get_ports clk]\nset_case_analysis 1 [get_ports {rst_n]\n");
  CHECK_THROWS(rith::read_sdc(a, "bad.sdc"), "bad.sdc:2:");
  std::istringstream b("set_case_analysis 1 [get_ports rst_n\n");
  CHECK_THROWS(rith::read_sdc(b, "bad.sdc"), "missing ']'");
  std::istringstream c("create_clock -period $P [get_ports clk]\n");
  CHECK_THROWS(rith::read_sdc(c, "bad.sdc"), "no variable 'P'");
  std::istringstream d("create_clock -period ten [get_ports clk]\n");
  CHECK_THROWS(rith::read_sdc(d, "bad.sdc"), "expects a number");
}

TEST(sdc_binds_to_netlist_inputs) {
  CHECK(rith::sdc_match("data", "data[3]") && rith::sdc_match("d*", "data[3]") && rith::sdc_match("data[3]", "data[3]"));
  CHECK(!rith::sdc_match("data[2]", "data[3]") && !rith::sdc_match("dat", "data[3]") && rith::sdc_match("r?t_n", "rst_n"));
  const auto lib = tiny_lib();
  const auto el = rith::elaborate(rith::read_verilog_design_file(kData + "/dc_style.v"), &lib);
  const auto sdc = rith::read_sdc_file(kData + "/dc_style.sdc");
  const auto b = rith::bind_sdc(sdc, el.netlist);
  CHECK(b.hold.size() == 2 && b.hold.at("rst_n") && !b.hold.at("se"));
  CHECK(b.clocks.size() == 1 && b.clocks.at("clk") == "clk");
  CHECK(b.warnings.empty());
  CHECK(rith::check_sdc_clocks(b, el.netlist).empty());

  std::istringstream in("create_clock -name C -period 5 [get_ports a]\nset_case_analysis 0 [get_ports clk]\n"
                        "set_case_analysis 1 [get_ports nope]\nset_case_analysis 0 [get_ports en]\nset_case_analysis 1 [get_ports en]\n");
  const auto b2 = rith::bind_sdc(rith::read_sdc(in, "x.sdc"), el.netlist);
  CHECK(b2.hold.size() == 1 && b2.hold.at("en"));  // the later value wins; the clock is not held
  std::string all;
  for (const auto& w : b2.warnings) all += w + "\n";
  CHECK(has(all, "x.sdc:2: set_case_analysis on 'clk' is not used: it is a clock"));
  CHECK(has(all, "x.sdc:3: set_case_analysis: counter_dc has no input 'nope'"));
  CHECK(has(all, "x.sdc:5: set_case_analysis 1 on 'en' replaces the 0 set at x.sdc:4"));
  const auto cw = rith::check_sdc_clocks(b2, el.netlist);
  CHECK(cw.size() == 2 && has(cw[0], "clocked by 'clk', which no create_clock") && has(cw[1], "SDC clock C ('a') clocks no flop"));
}

TEST(cli_sdc_holds_inputs_like_tie) {
  const std::string lib = kData + "/tiny.lib", v = kData + "/dc_style.v", sdc = kData + "/dc_style.sdc";
  const auto dir = fresh_dir("sdc");
  const std::string scanned = (dir / "scan.v").string();
  CHECK(cli({"scan", v, "--lib", lib, "-o", scanned, "-q"}).code == 0);
  const auto t = cli({"atpg", scanned, "--lib", lib, "--tie", "rst_n=1", "--tie", "se=0", "--stil", (dir / "t.stil").string()});
  const auto s = cli({"atpg", scanned, "--lib", lib, "--sdc", sdc, "--stil", (dir / "s.stil").string()});
  CHECK(t.code == 0 && s.code == 0);
  CHECK(has(s.out, "sdc           " + sdc + ": 2 clock(s) on 1 input(s) (1 virtual), 2 input(s) held by set_case_analysis"));
  CHECK(has(s.err, "rith does not know: set_dft_signal"));
  // Same patterns as the --tie run.
  CHECK(slurp(dir / "t.stil") == slurp(dir / "s.stil"));
  // A --tie wins over the SDC, with a warning.
  const auto o = cli({"atpg", v, "--lib", lib, "--sdc", sdc, "--tie", "rst_n=0"});
  CHECK(o.code == 0 && has(o.err, "--tie rst_n=0 replaces the SDC's set_case_analysis 1"));
  // The report has the SDC.
  const auto j = cli({"atpg", v, "--lib", lib, "--sdc", sdc, "--json", "-"});
  const auto rep = rith::cli::Json::parse(j.out);
  const auto* js = rep.find("result")->find("sdc");
  CHECK(js && js->find("held")->find("rst_n")->as_int() == 1 && js->find("clocks")->size() == 2);
  // Before the command, in a script, and for the loaded design.
  const auto pre = cli({"--sdc", sdc, "atpg", v, "--lib", lib});
  CHECK(pre.code == 0 && has(pre.out, "2 input(s) held"));
  const auto script = dir / "flow.tcl";
  std::ofstream(script) << "read_sdc " << sdc << "\nload " << v << " --lib " << lib << "\natpg\n";
  const auto sc = cli({"-f", script.string()});
  CHECK(sc.code == 0 && has(sc.out, "2 input(s) held"));
  // A bad file fails before anything runs.
  CHECK(cli({"atpg", v, "--lib", lib, "--sdc", kData + "/no_such.sdc"}).code == 1);
  // Scan insertion checks the clocks.
  std::ofstream(dir / "c.sdc") << "create_clock -name C1 -period 10 [get_ports clk1]\n";
  const auto sc2 = cli({"scan", kData + "/scan_domains.v", "--lib", lib, "--sdc", (dir / "c.sdc").string(), "-o",
                        (dir / "d.v").string()});
  CHECK(sc2.code == 0 && has(sc2.err, "clocked by 'clk2', which no create_clock"));
}
