// SPDX-License-Identifier: Apache-2.0
// An example rith plugin: one of each kind of slot, kept short so it reads as a
// template. Build it with rith (target rith_example_plugin) or on its own:
//
//   g++ -std=c++20 -shared -fPIC -I<rith>/include example_plugin.cpp
//       -L<build> -lrith_cli -lrith_core -o example_plugin.so   (one line)
//
// and use it:
//
//   rith --plugin build/plugins/rith_example_plugin.so plugins
//   rith --plugin ... tpi s9234.bench --method observe-cop --points 8
//   rith --plugin ... atpg s9234.bench --heuristic hardest-first
//   rith --plugin ... atpg s9234.bench --faults stems
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <numeric>
#include <random>

#include "rith/io.hpp"
#include "rith/plugin.hpp"
#include "rith/testability.hpp"

namespace {

using namespace rith;

// ---- TPI: observe points where COP says faults escape most ----
// Making net g directly observable changes the detection probability of its
// two stem faults from p*obs to p. The gain is the drop in their expected
// escapes after N random patterns, (1 - p*obs)^N - (1 - p)^N, summed over both
// faults. Points are taken best first; nets within `spacing` levels of fan-in
// behind a chosen point are skipped, since that point already helps them, and
// so are inverters and buffers right after it.
std::vector<TestPoint> observe_cop(const plugin::TpiRequest& req, plugin::Context& ctx) {
  std::vector<TestPoint> out;
  if (!req.observe) {
    ctx.print("observe-cop: observe points are turned off; nothing to do");
    return out;
  }
  const Netlist& nl = *req.netlist;
  const auto spacing = static_cast<int>(ctx.params.integer("spacing", 2));
  const double min_gain = ctx.params.number("min-gain", 0.01);
  const Cop cop = compute_cop(nl);
  const double n = static_cast<double>(req.patterns);
  auto escapes = [&](double p) { return std::pow(1.0 - std::clamp(p, 0.0, 1.0), n); };
  std::vector<std::pair<double, GateId>> gain;
  for (GateId g = 0; g < nl.size(); ++g) {
    if (!req.may_use(g)) continue;
    const double p1 = cop.p1[g], o = cop.obs[g];
    const double x = escapes(p1 * o) - escapes(p1) + escapes((1 - p1) * o) - escapes(1 - p1);
    if (x >= min_gain) gain.emplace_back(x, g);
  }
  std::sort(gain.begin(), gain.end(), [](const auto& a, const auto& b) {
    return a.first != b.first ? a.first > b.first : a.second < b.second;
  });
  std::vector<char> covered(nl.size(), 0);
  for (const auto& [x, g] : gain) {
    if (out.size() >= req.max_points) break;
    if (covered[g]) continue;
    out.push_back({g, TpKind::Observe});
    // An inverter or buffer right after the point would only repeat it.
    for (const GateId h : nl.fanouts(g))
      if (nl.gate(h).type == GateType::Not || nl.gate(h).type == GateType::Buf) covered[h] = 1;
    // Mark the fan-in cone up to `spacing` levels.
    std::vector<GateId> front = {g};
    for (int d = 0; d < spacing && !front.empty(); ++d) {
      std::vector<GateId> next;
      for (const GateId h : front)
        for (const GateId f : nl.fanins(h))
          if (!covered[f]) covered[f] = 1, next.push_back(f);
      front = std::move(next);
    }
  }
  (*ctx.report)["candidates_scored"] = gain.size();
  return out;
}

// ---- ATPG: target the hardest faults first (SCOAP) ----
// Hard faults tend to need specific tests; easy ones are then often caught by
// those tests' X fill and dynamic compaction for free.
std::vector<std::size_t> hardest_first(const Netlist& nl, const FaultList& fl, const std::vector<char>& detected,
                                       plugin::Context& ctx) {
  const Scoap sc = compute_scoap(nl);
  const bool easiest = ctx.params.text("order", "hardest") == "easiest";
  auto cost = [&](const Fault& f) -> std::uint64_t {
    // Exciting the fault means setting its net to the opposite of the stuck value.
    const GateId net = f.pin == Fault::kOutputPin ? f.gate : nl.fanins(f.gate)[static_cast<std::size_t>(f.pin)];
    const std::uint64_t cc = f.stuck_at_one ? sc.cc0[net] : sc.cc1[net];
    return std::min<std::uint64_t>(cc, kScoapInf) + std::min<std::uint64_t>(sc.co[f.gate], kScoapInf);
  };
  std::vector<std::size_t> order;
  for (std::size_t i = 0; i < fl.faults.size(); ++i)
    if (!detected[i]) order.push_back(i);
  std::vector<std::uint64_t> c(fl.faults.size());
  for (const std::size_t i : order) c[i] = cost(fl.faults[i]);
  std::stable_sort(order.begin(), order.end(),
                   [&](std::size_t a, std::size_t b) { return easiest ? c[a] < c[b] : c[a] > c[b]; });
  (*ctx.report)["ordered"] = order.size();
  return order;
}

// ---- ATPG: weighted random patterns before PODEM ----
// Each block of 64 tests gives every input its own probability of a 1, drawn
// from {w, 0.5, 1 - w}, so faults behind wide AND / OR trees get a chance.
std::vector<TestCube> weighted_random(const Netlist& nl, const FaultList&, plugin::Context& ctx) {
  const auto count = static_cast<std::size_t>(std::max(0LL, ctx.params.integer("patterns", 512)));
  const double w = ctx.params.number("weight", 0.85);
  std::mt19937_64 rng(ctx.seed * 7919 + 17);
  const std::size_t width = nl.inputs().size() + nl.flops().size();
  std::vector<TestCube> out;
  std::vector<double> p(width);
  for (std::size_t k = 0; k < count; ++k) {
    if (k % 64 == 0)
      for (auto& x : p) {
        const auto r = rng() % 3;
        x = r == 0 ? w : r == 1 ? 0.5 : 1 - w;
      }
    TestCube c(width);
    for (std::size_t i = 0; i < width; ++i)
      c[i] = static_cast<std::int8_t>(std::uniform_real_distribution<double>(0, 1)(rng) < p[i]);
    out.push_back(std::move(c));
  }
  return out;
}

// ---- fault list: stem faults only ----
FaultList stems(const Netlist& nl, plugin::Context&) {
  const FaultList all = build_fault_list(nl, false);  // uncollapsed
  FaultList out;
  for (const auto& f : all.faults)
    if (f.pin == Fault::kOutputPin) out.faults.push_back(f);
  out.weight.assign(out.faults.size(), 1);
  return out;
}

// ---- a command: the nets random patterns observe least ----
int worst_observed(cli::Session& s, const cli::Args& a) {
  const Netlist nl = read_netlist_file(a.pos[0]);
  const Cop cop = compute_cop(nl);
  std::vector<GateId> g(nl.size());
  std::iota(g.begin(), g.end(), GateId{0});
  std::stable_sort(g.begin(), g.end(), [&](GateId x, GateId y) { return cop.obs[x] < cop.obs[y]; });
  const std::size_t top = std::min(a.count("--top", 10), g.size());
  cli::Json& r = s.result()["nets"] = cli::Json::array();
  for (std::size_t k = 0; k < top; ++k) {
    s.print("%-32s obs %.3g\n", nl.gate(g[k]).name.c_str(), cop.obs[g[k]]);
    cli::Json j;
    j["net"] = nl.gate(g[k]).name;
    j["obs"] = cop.obs[g[k]];
    r.push_back(std::move(j));
  }
  return 0;
}

}  // namespace

RITH_PLUGIN("example", "0.1", "example methods: observe-cop TPI, hardest-first and weighted-random ATPG, stems") {
  registry.add_tpi_method({"observe-cop",
                           "observe points where COP expects the most escapes, spaced apart",
                           "Scores each net by how many expected escapes of its two stem faults an observe point "
                           "removes, then takes the best, skipping nets close behind a chosen point.",
                           {{"spacing", "N", "fan-in levels behind a point that are skipped", "2"},
                            {"min-gain", "X", "ignore nets that remove fewer expected escapes", "0.01"}},
                           observe_cop});
  registry.add_atpg_heuristic({"hardest-first", "PODEM targets the faults SCOAP rates hardest first", "",
                               {{"order", "hardest|easiest", "or the other way round", "hardest"}},
                               hardest_first, nullptr});
  registry.add_atpg_heuristic({"weighted-random", "weighted random patterns before PODEM", "",
                               {{"patterns", "N", "weighted random patterns to try", "512"},
                                {"weight", "W", "probability of a 1 for a biased input (or of a 0)", "0.85"}},
                               nullptr, weighted_random});
  registry.add_fault_list({"stems", "stuck-at faults on gate outputs only (no fanout branches), uncollapsed", "", {},
                           stems});
  cli::CommandSpec cmd;
  cmd.name = "worst-observed";
  cmd.args = "<netlist>";
  cmd.summary = "the nets random patterns observe least (COP)";
  cmd.min_args = cmd.max_args = 1;
  cmd.options = {{"--top", "N", "how many nets", "10", false, {}}};
  cmd.run = worst_observed;
  registry.add_command(std::move(cmd));
}
