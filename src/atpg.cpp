// SPDX-License-Identifier: Apache-2.0
#include "rith/atpg.hpp"

#include <algorithm>
#include <memory>
#include <ostream>
#include <random>
#include <span>
#include <stdexcept>

#include "rith/eval.hpp"
#include "rith/sat.hpp"

namespace rith {

std::string_view to_string(AtpgOutcome o) {
  switch (o) {
    case AtpgOutcome::Detected: return "detected";
    case AtpgOutcome::Redundant: return "redundant";
    case AtpgOutcome::Aborted: return "aborted";
  }
  return "?";
}

namespace {

// Three-valued logic: 0, 1, X.
constexpr std::uint8_t k0 = 0, k1 = 1, kX = 2;

std::uint8_t v_not(std::uint8_t a) { return a == kX ? kX : std::uint8_t(a ^ 1); }

// Evaluates a gate in three-valued logic; in(i) gives the value on pin i.
template <class In>
std::uint8_t eval3(GateType t, std::size_t n, In&& in) {
  switch (t) {
    case GateType::Const0: return k0;
    case GateType::Const1: return k1;
    case GateType::Buf: return in(0);
    case GateType::Not: return v_not(in(0));
    case GateType::And:
    case GateType::Nand: {
      std::uint8_t r = k1;
      for (std::size_t i = 0; i < n; ++i) {
        const auto v = in(i);
        if (v == k0) { r = k0; break; }
        if (v == kX) r = kX;
      }
      return t == GateType::And ? r : v_not(r);
    }
    case GateType::Or:
    case GateType::Nor: {
      std::uint8_t r = k0;
      for (std::size_t i = 0; i < n; ++i) {
        const auto v = in(i);
        if (v == k1) { r = k1; break; }
        if (v == kX) r = kX;
      }
      return t == GateType::Or ? r : v_not(r);
    }
    case GateType::Xor:
    case GateType::Xnor: {
      std::uint8_t r = k0;
      for (std::size_t i = 0; i < n; ++i) {
        const auto v = in(i);
        if (v == kX) return kX;
        r ^= v;
      }
      return t == GateType::Xor ? r : v_not(r);
    }
    case GateType::Mux2: {
      const auto s = in(0), a = in(1), b = in(2);
      if (s == k0) return a;
      if (s == k1) return b;
      return a == b ? a : kX;
    }
    default: return kX;
  }
}

bool inverting(GateType t) { return t == GateType::Not || t == GateType::Nand || t == GateType::Nor || t == GateType::Xnor; }

const char* vname(std::uint8_t v) { return v == k0 ? "0" : v == k1 ? "1" : "X"; }

}  // namespace


// ---------------------------------------------------------------------------
// Necessary assignments: direct implications (forward and backward), learned
// implications, and conflict detection. Values are for the good machine.
//
// `closure` starts from literals that every test must satisfy and adds what
// they force. Each step is a sound deduction, so a conflict proves that no
// test exists under the current assignment; stopping early at `cap` only means
// fewer conclusions.
struct Lit {
  GateId net;
  std::uint8_t val;
};

class Implicator {
 public:
  explicit Implicator(const Netlist& nl) : nl_(nl), req_(nl.size(), kX), learned(2 * nl.size()) {}

  // learned[2 * n + v]: literals that n = v forces, found by static learning.
  const Netlist& nl_;
  std::vector<std::uint8_t> req_;
  std::vector<std::vector<Lit>> learned;
  std::size_t learned_count = 0;

  // known(n) gives the value already fixed by simulation (kX if open).
  template <class Known>
  bool closure(std::span<const Lit> seeds, Known&& known, std::size_t cap, std::vector<Lit>* out) {
    conflict_ = false;
    steps_ = 0;
    cap_ = cap;
    queue_.clear();
    auto val = [&](GateId x) { return req_[x] != kX ? req_[x] : known(x); };
    auto set = [&](GateId x, std::uint8_t v) {
      if (conflict_) return;
      const std::uint8_t cur = val(x);
      if (cur == v) return;
      if (cur != kX) { conflict_ = true; return; }
      req_[x] = v;
      touched_.push_back(x);
      if (++steps_ <= cap_) queue_.push_back(x);
    };
    auto backward = [&](GateId x) {
      const GateType t = nl_.gate(x).type;
      if (is_source(t) || t == GateType::Const0 || t == GateType::Const1) return;
      const auto fi = nl_.fanins(x);
      const std::uint8_t v = val(x);
      if (v == kX) return;
      const std::uint8_t r = eval3(t, fi.size(), [&](std::size_t i) { return val(fi[i]); });
      if (r != kX && r != v) { conflict_ = true; return; }
      switch (t) {
        case GateType::Buf: set(fi[0], v); break;
        case GateType::Not: set(fi[0], v_not(v)); break;
        case GateType::And:
        case GateType::Nand:
        case GateType::Or:
        case GateType::Nor: {
          const bool and_like = t == GateType::And || t == GateType::Nand;
          const std::uint8_t core = (t == GateType::Nand || t == GateType::Nor) ? v_not(v) : v;
          const std::uint8_t ctrl = and_like ? k0 : k1, nc = v_not(ctrl);
          if (core == nc) {  // output not controlled: every input non-controlling
            for (GateId i : fi) set(i, nc);
          } else {  // some input must be controlling; if only one can be, it is
            GateId open = kNoGate;
            std::size_t n_open = 0;
            for (GateId i : fi) {
              const auto vi = val(i);
              if (vi == ctrl) return;  // already satisfied
              if (vi == kX) { open = i; ++n_open; }
            }
            if (n_open == 1) set(open, ctrl);
          }
          break;
        }
        case GateType::Xor:
        case GateType::Xnor: {
          GateId open = kNoGate;
          std::size_t n_open = 0;
          std::uint8_t parity = t == GateType::Xnor ? 1 : 0;
          for (GateId i : fi) {
            const auto vi = val(i);
            if (vi == kX) { open = i; ++n_open; } else parity ^= vi;
          }
          if (n_open == 1) set(open, std::uint8_t(v ^ parity));
          break;
        }
        case GateType::Mux2: {
          const auto sv = val(fi[0]);
          if (sv != kX) { set(fi[sv == k0 ? 1 : 2], v); break; }
          if (val(fi[1]) == v_not(v)) set(fi[0], k1);
          if (val(fi[2]) == v_not(v)) set(fi[0], k0);
          break;
        }
        default: break;
      }
    };
    for (const Lit& l : seeds) set(l.net, l.val);
    for (std::size_t q = 0; q < queue_.size() && !conflict_; ++q) {
      const GateId x = queue_[q];
      const std::uint8_t v = req_[x];
      for (const Lit& l : learned[2 * x + v]) set(l.net, l.val);
      backward(x);
      for (GateId o : nl_.fanouts(x)) {
        if (conflict_) break;
        const GateType t = nl_.gate(o).type;
        if (is_source(t)) continue;
        const auto fo = nl_.fanins(o);
        const std::uint8_t r = eval3(t, fo.size(), [&](std::size_t i) { return val(fo[i]); });
        if (r != kX) set(o, r);
        if (!conflict_ && val(o) != kX) backward(o);
      }
    }
    if (out) {
      out->clear();
      for (GateId x : touched_) out->push_back({x, req_[x]});
    }
    for (GateId x : touched_) req_[x] = kX;
    touched_.clear();
    return !conflict_;
  }

  // SOCRATES static learning (Schulz, Trischler and Sarfert, 1988): for each
  // net n and value v, find what n = v implies; when it implies m = w and the
  // opposite value at m says nothing by direct implication (an AND output 0,
  // an OR output 1, ...), record the contrapositive m = !w  =>  n = !v.
  void learn(const std::vector<std::uint8_t>& base, std::size_t cap, std::size_t max_total) {
    std::vector<Lit> implied;
    const Lit* seed = nullptr;
    for (GateId x = 0; x < nl_.size(); ++x) {
      const GateType tx = nl_.gate(x).type;
      if (tx == GateType::Const0 || tx == GateType::Const1 || base[x] != kX) continue;
      for (std::uint8_t v : {k0, k1}) {
        const Lit l{x, v};
        seed = &l;
        if (!closure(std::span<const Lit>(seed, 1), [&](GateId n) { return base[n]; }, cap, &implied)) continue;
        for (const Lit& m : implied) {
          if (m.net == x) continue;
          const GateType t = nl_.gate(m.net).type;
          const bool useful = (t == GateType::And && m.val == k1) || (t == GateType::Nand && m.val == k0) ||
                              (t == GateType::Or && m.val == k0) || (t == GateType::Nor && m.val == k1);
          if (!useful) continue;
          learned[2 * m.net + v_not(m.val)].push_back({x, v_not(v)});
          if (++learned_count >= max_total) return;
        }
      }
    }
  }

 private:
  bool conflict_ = false;
  std::size_t steps_ = 0, cap_ = 0;
  std::vector<GateId> queue_, touched_;
};

struct Podem::Impl {
  const Netlist& nl;
  Scoap scoap;
  std::vector<std::size_t> source_index;  // gate -> position in the cube, or npos
  std::vector<GateId> sources;            // inputs then flops
  std::vector<char> is_obs;               // nets observed by an output or a flop D input
  std::vector<GateId> obs;
  std::vector<std::uint8_t> base;         // all sources X, constants implied
  // Per-fault state.
  std::vector<std::uint8_t> g, f;
  Fault fault;
  GateId site = kNoGate;  // net whose good value excites the fault
  std::uint8_t stuck = 0;
  std::vector<GateId> cone;  // gates the fault effect can reach, in level order
  std::vector<char> in_cone;
  std::vector<std::vector<GateId>> buckets;
  std::vector<char> queued;
  std::vector<std::uint32_t> stamp;
  std::uint32_t stamp_now = 0;
  std::vector<std::string>* trace = nullptr;
  // SOCRATES-style additions.
  Implicator imp;
  std::vector<GateId> ipdom;      // immediate post-dominator toward the outputs; kSink, or kNoGate if dead
  std::vector<std::uint32_t> pos; // position in topo order (kSink is last)
  GateId kSink = 0;
  bool use_us = true;             // unique sensitization and learned implications this run
  std::vector<Lit> sreq;          // necessary assignments for the current fault
  std::vector<Lit> scratch_lits, seeds;
  std::size_t closure_cap = 2000;

  HeldInputs held;

  Impl(const Netlist& n, bool learning, const HeldInputs& hold) : nl(n), scoap(compute_scoap(n)), imp(n), held(hold) {
    const std::size_t N = nl.size();
    source_index.assign(N, SIZE_MAX);
    for (GateId i : nl.inputs()) { source_index[i] = sources.size(); sources.push_back(i); }
    for (GateId i : nl.flops()) { source_index[i] = sources.size(); sources.push_back(i); }
    is_obs.assign(N, 0);
    auto add_obs = [&](GateId d) { if (!is_obs[d]) { is_obs[d] = 1; obs.push_back(d); } };
    for (const auto& [name, d] : nl.outputs()) add_obs(d);
    for (GateId ff : nl.flops()) add_obs(nl.fanins(ff)[0]);
    // Values with every input and flop at X. Constants (tie-offs) are known
    // here, so PODEM never takes them for decisions.
    base.assign(N, kX);
    for (const auto& [h, v] : held) base[h] = v ? k1 : k0;
    for (GateId gid : nl.topo_order()) {
      const GateType t = nl.gate(gid).type;
      if (t == GateType::Input || t == GateType::Dff) continue;
      const auto fi = nl.fanins(gid);
      base[gid] = eval3(t, fi.size(), [&](std::size_t i) { return base[fi[i]]; });
    }
    buckets.resize(nl.depth() + 1);
    queued.assign(N, 0);
    in_cone.assign(N, 0);
    stamp.assign(N, 0);
    // Post-dominators (Cooper, Harvey and Kennedy's intersection) on the graph of
    // gates plus a sink that every observed net feeds.
    kSink = static_cast<GateId>(N);
    pos.assign(N + 1, 0);
    const auto& topo = nl.topo_order();
    for (std::size_t i = 0; i < topo.size(); ++i) pos[topo[i]] = static_cast<std::uint32_t>(i);
    pos[kSink] = static_cast<std::uint32_t>(N);
    ipdom.assign(N + 1, kNoGate);
    ipdom[kSink] = kSink;
    for (std::size_t i = topo.size(); i-- > 0;) {
      const GateId x = topo[i];
      GateId d = is_obs[x] ? kSink : kNoGate;
      for (GateId o : nl.fanouts(x)) {
        if (is_source(nl.gate(o).type) || ipdom[o] == kNoGate) continue;
        d = d == kNoGate ? o : intersect(d, o);
      }
      ipdom[x] = d;
    }
    if (learning) imp.learn(base, 1000, 8 * N + 1024);  // per-literal implication cap, total cap
  }

  GateId intersect(GateId a, GateId b) const {
    while (a != b) {
      while (pos[a] < pos[b]) a = ipdom[a];
      while (pos[b] < pos[a]) b = ipdom[b];
    }
    return a;
  }

  // Side inputs of a gate the fault effect must pass through: those that cannot
  // carry the effect must hold the non-controlling value. Returns false if one
  // already holds the controlling value.
  bool mandatory_sides(GateId d, std::vector<Lit>& out) const {
    const GateType t = nl.gate(d).type;
    if (t != GateType::And && t != GateType::Nand && t != GateType::Or && t != GateType::Nor) return true;
    const std::uint8_t nc = (t == GateType::And || t == GateType::Nand) ? k1 : k0;
    const auto fi = nl.fanins(d);
    for (std::size_t i = 0; i < fi.size(); ++i) {
      if (fault.pin >= 0 && fault.gate == d && static_cast<std::size_t>(fault.pin) == i) continue;
      if (in_cone[fi[i]]) continue;  // may carry the effect
      if (g[fi[i]] == v_not(nc)) return false;
      if (g[fi[i]] == kX) out.push_back({fi[i], nc});
    }
    return true;
  }

  // Faulty-machine value on pin i of gate gid (the fault may sit on that pin).
  std::uint8_t fpin(GateId gid, std::size_t i) const {
    if (fault.pin >= 0 && fault.gate == gid && static_cast<std::size_t>(fault.pin) == i) return stuck;
    return f[nl.fanins(gid)[i]];
  }
  bool effect_on_pin(GateId gid, std::size_t i) const {
    const std::uint8_t a = g[nl.fanins(gid)[i]], b = fpin(gid, i);
    return a != kX && b != kX && a != b;
  }
  bool effect_at(GateId n) const { return g[n] != kX && f[n] != kX && g[n] != f[n]; }

  void eval_gate(GateId gid) {
    const GateType t = nl.gate(gid).type;
    const auto fi = nl.fanins(gid);
    g[gid] = eval3(t, fi.size(), [&](std::size_t i) { return g[fi[i]]; });
    if (fault.pin < 0 && fault.gate == gid) f[gid] = stuck;
    else if (in_cone[gid]) f[gid] = eval3(t, fi.size(), [&](std::size_t i) { return fpin(gid, i); });
    else f[gid] = g[gid];
  }

  // Event-driven implication after the value of one source changed.
  void imply_from(GateId src) {
    std::size_t pending = 0;
    auto schedule = [&](GateId h) {
      for (GateId o : nl.fanouts(h))
        if (!queued[o] && !is_source(nl.gate(o).type)) {
          queued[o] = 1;
          buckets[nl.level(o)].push_back(o);
          ++pending;
        }
    };
    schedule(src);
    for (std::size_t lv = 0; pending && lv < buckets.size(); ++lv) {
      auto& b = buckets[lv];
      for (std::size_t k = 0; k < b.size(); ++k) {
        const GateId h = b[k];
        queued[h] = 0;
        --pending;
        const auto og = g[h], of = f[h];
        eval_gate(h);
        if (g[h] != og || f[h] != of) schedule(h);
      }
      b.clear();
    }
  }

  void assign(GateId src, std::uint8_t v) {
    g[src] = v;
    f[src] = (fault.pin < 0 && fault.gate == src) ? stuck : v;
    imply_from(src);
  }

  void setup(const Fault& flt) {
    fault = flt;
    stuck = flt.stuck_at_one ? k1 : k0;
    site = flt.pin < 0 ? flt.gate : nl.fanins(flt.gate)[static_cast<std::size_t>(flt.pin)];
    for (GateId h : cone) in_cone[h] = 0;
    cone.clear();
    // Fanout cone of the gate where the faulty machine first differs.
    std::vector<GateId> stack{flt.gate};
    in_cone[flt.gate] = 1;
    while (!stack.empty()) {
      const GateId h = stack.back();
      stack.pop_back();
      cone.push_back(h);
      for (GateId o : nl.fanouts(h))
        if (!in_cone[o] && !is_source(nl.gate(o).type)) { in_cone[o] = 1; stack.push_back(o); }
    }
    std::sort(cone.begin(), cone.end(), [&](GateId a, GateId b) {
      return nl.level(a) != nl.level(b) ? nl.level(a) < nl.level(b) : a < b;
    });
    g = base;
    f = base;
    // The faulty machine starts from all-X sources too; evaluate the cone once.
    for (GateId h : cone) {
      if (is_source(nl.gate(h).type)) {
        if (flt.pin < 0 && h == flt.gate) f[h] = stuck;
        continue;
      }
      eval_gate(h);
    }
  }

  // Necessary assignments of the fault before any decision: excite it, and
  // sensitize every gate all its paths to an output go through (static unique
  // sensitization). False means the fault is redundant.
  bool static_requirements() {
    sreq.clear();
    if (!use_us) return true;
    seeds.clear();
    seeds.push_back({site, v_not(stuck)});
    const bool dff_pin = fault.pin >= 0 && nl.gate(fault.gate).type == GateType::Dff;
    if (!dff_pin) {
      GateId d = fault.pin >= 0 ? fault.gate : ipdom[fault.gate];
      if (d == kNoGate) return false;  // the effect can reach no output
      for (; d != kSink; d = ipdom[d])
        if (!mandatory_sides(d, seeds)) return false;
    }
    return imp.closure(seeds, [&](GateId n) { return g[n]; }, closure_cap, &sreq);
  }

  // Dynamic unique sensitization: gates every path from the current D-frontier
  // goes through, their side inputs, and what those force. False on a conflict.
  bool dynamic_requirements(const std::vector<GateId>& live, std::vector<Lit>& must) {
    must.clear();
    if (!use_us || live.empty()) return true;
    GateId d = live[0];
    for (std::size_t i = 1; i < live.size(); ++i) d = intersect(d, live[i]);
    seeds.clear();
    for (; d != kSink && d != kNoGate; d = ipdom[d])
      if (!mandatory_sides(d, seeds)) return false;
    if (seeds.empty()) return true;
    must = seeds;
    return imp.closure(seeds, [&](GateId n) { return g[n]; }, closure_cap, nullptr);
  }

  bool detected() const {
    if (fault.pin >= 0 && nl.gate(fault.gate).type == GateType::Dff)  // a flop D pin is observed itself
      return g[site] != kX && g[site] != stuck;
    for (GateId o : obs)
      if (effect_at(o)) return true;
    return false;
  }

  // Gates whose output is still open (an X in either machine) with a fault
  // effect on an input.
  void d_frontier(std::vector<GateId>& out) const {
    out.clear();
    for (GateId h : cone) {
      if (is_source(nl.gate(h).type)) continue;
      if (g[h] != kX && f[h] != kX) continue;
      const std::size_t n = nl.fanins(h).size();
      for (std::size_t i = 0; i < n; ++i)
        if (effect_on_pin(h, i)) { out.push_back(h); break; }
    }
  }

  // Is there a path of open nets from h to an observed net?
  bool x_path(GateId h) {
    ++stamp_now;
    std::vector<GateId> stack{h};
    stamp[h] = stamp_now;
    while (!stack.empty()) {
      const GateId x = stack.back();
      stack.pop_back();
      if (is_obs[x]) return true;
      for (GateId o : nl.fanouts(x)) {
        if (stamp[o] == stamp_now || is_source(nl.gate(o).type)) continue;
        stamp[o] = stamp_now;
        if (g[o] != kX && f[o] != kX && g[o] == f[o]) continue;  // blocked
        stack.push_back(o);
      }
    }
    return false;
  }

  std::vector<GateId> live_;
  std::vector<Lit> must_;

  std::uint32_t cc(GateId n, std::uint8_t v) const { return v == k1 ? scoap.cc1[n] : scoap.cc0[n]; }

  // An objective (net, value) that moves the test forward, or false when the
  // test is no longer possible from here.
  bool objective(GateId& net, std::uint8_t& val, std::vector<GateId>& frontier) {
    if (g[site] == stuck) return false;  // the fault can no longer be excited
    // A necessary assignment already contradicted: no test below this point.
    for (const Lit& l : sreq)
      if (g[l.net] != kX && g[l.net] != l.val) return false;
    if (g[site] == kX) {
      net = site;
      val = v_not(stuck);
      return true;
    }
    d_frontier(frontier);
    live_.clear();
    GateId best = kNoGate;
    for (GateId h : frontier) {
      if (!x_path(h)) continue;
      live_.push_back(h);
      if (best == kNoGate || scoap.co[h] < scoap.co[best] || (scoap.co[h] == scoap.co[best] && h < best)) best = h;
    }
    if (best == kNoGate) return false;
    if (!dynamic_requirements(live_, must_)) return false;
    // Necessary assignments first, the hardest first (fail early).
    {
      GateId pick = kNoGate;
      std::uint8_t pv = kX;
      auto consider = [&](const Lit& l) {
        if (g[l.net] != kX) return;
        if (pick == kNoGate || cc(l.net, l.val) > cc(pick, pv)) { pick = l.net; pv = l.val; }
      };
      for (const Lit& l : sreq) consider(l);
      for (const Lit& l : must_) consider(l);
      if (pick != kNoGate) { net = pick; val = pv; return true; }
    }
    const GateType t = nl.gate(best).type;
    const auto fi = nl.fanins(best);
    auto open = [&](std::size_t i) { return g[fi[i]] == kX || fpin(best, i) == kX; };
    switch (t) {
      case GateType::And:
      case GateType::Nand:
      case GateType::Or:
      case GateType::Nor: {
        const std::uint8_t nc = (t == GateType::And || t == GateType::Nand) ? k1 : k0;
        for (std::size_t i = 0; i < fi.size(); ++i)
          if (g[fi[i]] == kX) { net = fi[i]; val = nc; return true; }
        break;
      }
      case GateType::Xor:
      case GateType::Xnor: {
        GateId pick = kNoGate;
        for (std::size_t i = 0; i < fi.size(); ++i)
          if (g[fi[i]] == kX) {
            const GateId c = fi[i];
            if (pick == kNoGate || std::min(scoap.cc0[c], scoap.cc1[c]) < std::min(scoap.cc0[pick], scoap.cc1[pick]))
              pick = c;
          }
        if (pick != kNoGate) {
          net = pick;
          val = scoap.cc0[pick] <= scoap.cc1[pick] ? k0 : k1;
          return true;
        }
        break;
      }
      case GateType::Mux2: {
        if (effect_on_pin(best, 0)) {  // effect on the select: the data inputs must differ
          for (std::size_t i = 1; i <= 2; ++i)
            if (g[fi[i]] == kX) {
              const std::uint8_t other = g[fi[3 - i]];
              net = fi[i];
              val = other == kX ? k0 : v_not(other);
              return true;
            }
        } else {
          const std::uint8_t want = effect_on_pin(best, 1) ? k0 : k1;
          if (g[fi[0]] == kX) { net = fi[0]; val = want; return true; }
        }
        break;
      }
      default: break;
    }
    // The good machine is settled at every side input; an open faulty value
    // remains. Aim at any open input so its X source gets assigned.
    for (std::size_t i = 0; i < fi.size(); ++i)
      if (open(i)) { net = fi[i]; val = k0; return true; }
    return false;
  }

  // Walks back from an objective to an unassigned source (Goel's backtrace).
  std::pair<GateId, std::uint8_t> backtrace(GateId net, std::uint8_t val) {
    while (!is_source(nl.gate(net).type)) {
      const GateType t = nl.gate(net).type;
      const auto fi = nl.fanins(net);
      std::uint8_t want = inverting(t) ? v_not(val) : val;
      GateId next = kNoGate;
      auto open_g = [&](GateId x) { return g[x] == kX; };
      auto open_any = [&](std::size_t i) { return g[fi[i]] == kX || fpin(net, i) == kX; };
      switch (t) {
        case GateType::Buf:
        case GateType::Not: next = fi[0]; break;
        case GateType::And:
        case GateType::Nand:
        case GateType::Or:
        case GateType::Nor: {
          // want is the value needed at the input side of the AND/OR core.
          const bool and_like = t == GateType::And || t == GateType::Nand;
          const bool all_inputs = and_like ? want == k1 : want == k0;  // every input must be set
          for (GateId x : fi) {
            if (!open_g(x)) continue;
            if (next == kNoGate) { next = x; continue; }
            const auto a = cc(x, want), b = cc(next, want);
            if (all_inputs ? a > b : a < b) next = x;
          }
          break;
        }
        case GateType::Xor:
        case GateType::Xnor: {
          std::uint8_t parity = 0;
          for (GateId x : fi) {
            if (open_g(x)) {
              if (next == kNoGate || std::min(scoap.cc0[x], scoap.cc1[x]) < std::min(scoap.cc0[next], scoap.cc1[next]))
                next = x;
            } else {
              parity ^= g[x];
            }
          }
          // Other open inputs are taken as 0 for now.
          want = std::uint8_t(want ^ parity);
          break;
        }
        case GateType::Mux2: {
          const std::uint8_t s = g[fi[0]], a = g[fi[1]], b = g[fi[2]];
          want = val;
          if (s == kX) {
            if (a == val) { next = fi[0]; want = k0; }
            else if (b == val) { next = fi[0]; want = k1; }
            else if (a == kX && b == kX) next = cc(fi[1], val) <= cc(fi[2], val) ? fi[1] : fi[2];
            else if (a == kX) next = fi[1];
            else if (b == kX) next = fi[2];
          } else {
            next = fi[s == k0 ? 1 : 2];
          }
          break;
        }
        default: break;
      }
      if (next == kNoGate || !open_g(next)) {
        // Only the faulty machine is open here; follow any open input.
        next = kNoGate;
        for (std::size_t i = 0; i < fi.size(); ++i)
          if (open_any(i)) { next = fi[i]; break; }
        if (next == kNoGate) throw std::logic_error("PODEM backtrace found no open input at " + nl.gate(net).name);
        want = k0;
      }
      net = next;
      val = want;
    }
    if (source_index[net] == SIZE_MAX)
      throw std::logic_error("PODEM backtrace ended at " + nl.gate(net).name + ", which is not an input or flop");
    return {net, val};
  }

  PodemResult run(const Fault& flt, const PodemConfig& cfg) {
    PodemResult r;
    trace = cfg.trace ? &r.trace : nullptr;
    use_us = cfg.learning;
    setup(flt);
    if (cfg.fixed) {
      const TestCube& fx = *cfg.fixed;
      if (fx.size() != sources.size()) throw std::invalid_argument("PODEM: fixed cube has the wrong width");
      for (std::size_t k = 0; k < sources.size(); ++k)
        if (fx[k] >= 0 && g[sources[k]] == kX) assign(sources[k], fx[k] ? k1 : k0);
    }
    // Within a fixed cube, running out of choices only means this cube cannot
    // be extended to the fault.
    const AtpgOutcome exhausted = cfg.fixed ? AtpgOutcome::Aborted : AtpgOutcome::Redundant;
    if (!static_requirements()) {
      r.outcome = exhausted;
      if (trace) trace->push_back("fault " + describe(nl, flt));
      if (trace) trace->push_back("necessary assignments conflict: redundant");
      return r;
    }
    struct Decision {
      GateId src;
      std::uint8_t val;
      bool flipped;
    };
    std::vector<Decision> stack;
    std::vector<GateId> frontier;
    auto note = [&](const std::string& s) { if (trace) trace->push_back(s); };
    note("fault " + describe(nl, flt));
    while (true) {
      if (detected()) {
        r.outcome = AtpgOutcome::Detected;
        r.cube.assign(sources.size(), -1);
        if (cfg.fixed) r.cube = *cfg.fixed;
        for (const auto& d : stack) r.cube[source_index[d.src]] = static_cast<std::int8_t>(d.val);
        for (const auto& [h, v] : held) r.cube[source_index[h]] = v ? 1 : 0;
        note("detected");
        return r;
      }
      GateId net = kNoGate;
      std::uint8_t val = kX;
      if (objective(net, val, frontier)) {
        note("objective " + nl.gate(net).name + "=" + vname(val));
        const auto [src, v] = backtrace(net, val);
        note("backtrace -> " + nl.gate(src).name + "=" + vname(v));
        stack.push_back({src, v, false});
        ++r.decisions;
        assign(src, v);
        continue;
      }
      // Backtrack.
      while (!stack.empty() && stack.back().flipped) {
        assign(stack.back().src, kX);
        stack.pop_back();
      }
      if (stack.empty()) {
        r.outcome = exhausted;
        note(cfg.fixed ? "no test within the fixed cube" : "search space exhausted: redundant");
        return r;
      }
      if (cfg.backtrack_limit && r.backtracks >= cfg.backtrack_limit) {
        r.outcome = AtpgOutcome::Aborted;
        note("backtrack limit reached: aborted");
        return r;
      }
      auto& d = stack.back();
      d.val = v_not(d.val);
      d.flipped = true;
      ++r.backtracks;
      note("backtrack " + nl.gate(d.src).name + "=" + vname(d.val));
      assign(d.src, d.val);
    }
  }
};

Podem::Podem(const Netlist& nl, bool learning, const HeldInputs& hold) : nl_(nl) {
  if (!nl.finalized()) throw NetlistError("Podem requires a finalized netlist");
  for (const auto& [h, v] : hold)
    if (h >= nl.size() || nl.gate(h).type != GateType::Input) throw NetlistError("a held net is not an input");
  impl_ = std::make_shared<Impl>(nl, learning, hold);
}

std::size_t Podem::learned() const { return impl_->imp.learned_count; }

std::vector<LearnedImplication> Podem::learned_implications() const {
  std::vector<LearnedImplication> v;
  for (GateId n = 0; n < nl_.size(); ++n)
    for (std::uint8_t b : {k0, k1})
      for (const Lit& l : impl_->imp.learned[2 * n + b]) v.push_back({n, b == k1, l.net, l.val == k1});
  return v;
}

PodemResult Podem::generate(const Fault& f, const PodemConfig& cfg) { return impl_->run(f, cfg); }


// ---------------------------------------------------------------------------
// SAT-based test generation (Larrabee, "Test pattern generation using Boolean
// satisfiability", IEEE TCAD 1992), used for the faults PODEM aborts.
//
// Variables: the good value of every net in the fanin of the fault cone, and
// the faulty value of every net in the cone (outside it the two are equal).
// Each gate becomes its CNF (Tseitin). The fault site must hold the opposite of
// the stuck value. Path variables d (active-path, as in TEGUS) say a net
// differs between the machines and passes the difference on: d at the root,
// and d at a net implies d at one of its fanouts, or the net is observed.
class SatAtpg {
 public:
  SatAtpg(const Netlist& nl, const HeldInputs& hold) : nl_(nl), held_(hold), is_obs_(nl.size(), 0), in_cone_(nl.size(), 0), in_sup_(nl.size(), 0),
                                        gv_(nl.size(), kNone), fv_(nl.size(), kNone), dv_(nl.size(), kNone) {
    for (const auto& [name, d] : nl.outputs()) is_obs_[d] = 1;
    for (GateId ff : nl.flops()) is_obs_[nl.fanins(ff)[0]] = 1;
    source_index_.assign(nl.size(), SIZE_MAX);
    std::size_t k = 0;
    for (GateId i : nl.inputs()) source_index_[i] = k++;
    for (GateId i : nl.flops()) source_index_[i] = k++;
    width_ = k;
  }

  PodemResult generate(const Fault& flt, std::uint64_t conflict_limit) {
    PodemResult r;
    reset();
    const std::uint8_t stuck = flt.stuck_at_one ? 1 : 0;
    const GateId site = flt.pin < 0 ? flt.gate : nl_.fanins(flt.gate)[static_cast<std::size_t>(flt.pin)];
    const bool dff_pin = flt.pin >= 0 && nl_.gate(flt.gate).type == GateType::Dff;
    // Fault cone (where the faulty machine may differ).
    if (!dff_pin) {
      std::vector<GateId> st{flt.gate};
      mark(in_cone_, cone_, flt.gate);
      while (!st.empty()) {
        const GateId h = st.back();
        st.pop_back();
        for (GateId o : nl_.fanouts(h))
          if (!in_cone_[o] && !is_source(nl_.gate(o).type)) { mark(in_cone_, cone_, o); st.push_back(o); }
      }
    }
    // Good-machine support: the fanin of the cone and of the site.
    {
      std::vector<GateId> st;
      auto add = [&](GateId x) { if (!in_sup_[x]) { mark(in_sup_, sup_, x); st.push_back(x); } };
      add(site);
      for (GateId h : cone_) add(h);
      while (!st.empty()) {
        const GateId h = st.back();
        st.pop_back();
        if (is_source(nl_.gate(h).type)) continue;
        for (GateId f : nl_.fanins(h)) add(f);
      }
    }
    SatSolver s;
    const std::uint32_t vtrue = s.new_var();
    s.add_clause({sat_pos(vtrue)});
    for (GateId x : sup_) gv_[x] = s.new_var();
    for (GateId x : sup_) encode(s, x, [&](GateId f) { return sat_pos(gv_[f]); }, sat_pos(gv_[x]));
    for (const auto& [h, v] : held_)
      if (in_sup_[h]) s.add_clause({v ? sat_pos(gv_[h]) : sat_neg(gv_[h])});
    // Excitation.
    s.add_clause({stuck ? sat_neg(gv_[site]) : sat_pos(gv_[site])});
    if (!dff_pin) {
      for (GateId x : cone_) fv_[x] = s.new_var();
      const SatLit kStuck = stuck ? sat_pos(vtrue) : sat_neg(vtrue);
      for (GateId x : cone_) {
        if (flt.pin < 0 && x == flt.gate) {
          s.add_clause({stuck ? sat_pos(fv_[x]) : sat_neg(fv_[x])});
          continue;
        }
        if (is_source(nl_.gate(x).type)) continue;  // only the stem-fault source can be in the cone
        const auto fi = nl_.fanins(x);
        std::size_t pin = 0;
        encode(s, x,
               [&](GateId f) {
                 const std::size_t i = pin++;
                 if (flt.pin >= 0 && x == flt.gate && static_cast<std::size_t>(flt.pin) == i) return kStuck;
                 return in_cone_[f] ? sat_pos(fv_[f]) : sat_pos(gv_[f]);
               },
               sat_pos(fv_[x]));
        (void)fi;
      }
      // Active path.
      for (GateId x : cone_) dv_[x] = s.new_var();
      for (GateId x : cone_) {
        const SatLit d = sat_pos(dv_[x]), g = sat_pos(gv_[x]), f = sat_pos(fv_[x]);
        s.add_clause({sat_not(d), g, f});
        s.add_clause({sat_not(d), sat_not(g), sat_not(f)});
        if (is_obs_[x]) continue;
        std::vector<SatLit> next{sat_not(d)};
        for (GateId o : nl_.fanouts(x))
          if (in_cone_[o] && !is_source(nl_.gate(o).type)) next.push_back(sat_pos(dv_[o]));
        s.add_clause(next);
      }
      s.add_clause({sat_pos(dv_[flt.gate])});
    }
    const SatResult res = s.solve(conflict_limit);
    r.backtracks = s.conflicts();
    if (res == SatResult::Unsat) { r.outcome = AtpgOutcome::Redundant; return r; }
    if (res == SatResult::Unknown) { r.outcome = AtpgOutcome::Aborted; return r; }
    r.outcome = AtpgOutcome::Detected;
    r.cube.assign(width_, -1);
    for (GateId x : sup_)
      if (source_index_[x] != SIZE_MAX) r.cube[source_index_[x]] = s.model_value(gv_[x]) ? 1 : 0;
    for (const auto& [h, v] : held_) r.cube[source_index_[h]] = v ? 1 : 0;
    return r;
  }

 private:
  static constexpr std::uint32_t kNone = 0xFFFFFFFFu;
  void mark(std::vector<char>& m, std::vector<GateId>& list, GateId x) { m[x] = 1; list.push_back(x); }
  void reset() {
    for (GateId x : cone_) { in_cone_[x] = 0; fv_[x] = dv_[x] = kNone; }
    for (GateId x : sup_) { in_sup_[x] = 0; gv_[x] = kNone; }
    cone_.clear();
    sup_.clear();
  }

  // CNF of gate x with output literal y; in(f) gives the literal of fanin net f
  // (called once per pin, in order).
  template <class In>
  void encode(SatSolver& s, GateId x, In&& in, SatLit y) {
    const GateType t = nl_.gate(x).type;
    const auto fi = nl_.fanins(x);
    std::vector<SatLit> a;
    if (!is_source(t))
      for (GateId f : fi) a.push_back(in(f));
    switch (t) {
      case GateType::Input:
      case GateType::Dff:
      case GateType::Undefined: return;
      case GateType::Const0: s.add_clause({sat_not(y)}); return;
      case GateType::Const1: s.add_clause({y}); return;
      case GateType::Buf:
        s.add_clause({sat_not(y), a[0]});
        s.add_clause({y, sat_not(a[0])});
        return;
      case GateType::Not:
        s.add_clause({sat_not(y), sat_not(a[0])});
        s.add_clause({y, a[0]});
        return;
      case GateType::And:
      case GateType::Nand:
      case GateType::Or:
      case GateType::Nor: {
        // Normalize to AND: OR(a) = NOT AND(NOT a).
        const bool or_like = t == GateType::Or || t == GateType::Nor;
        const bool inv = t == GateType::Nand || t == GateType::Or;  // output = NOT AND(core inputs)
        const SatLit out = inv ? sat_not(y) : y;
        std::vector<SatLit> big{out};
        for (SatLit l : a) {
          const SatLit li = or_like ? sat_not(l) : l;
          s.add_clause({sat_not(out), li});
          big.push_back(sat_not(li));
        }
        s.add_clause(big);
        return;
      }
      case GateType::Xor:
      case GateType::Xnor: {
        SatLit acc = a[0];
        for (std::size_t i = 1; i < a.size(); ++i) {
          const SatLit z = (i + 1 == a.size()) ? (t == GateType::Xnor ? sat_not(y) : y) : sat_pos(s.new_var());
          xor2(s, z, acc, a[i]);
          acc = z;
        }
        if (a.size() == 1) {  // degenerate one-input XOR
          const SatLit z = t == GateType::Xnor ? sat_not(y) : y;
          s.add_clause({sat_not(z), acc});
          s.add_clause({z, sat_not(acc)});
        }
        return;
      }
      case GateType::Mux2: {
        const SatLit sel = a[0], d0 = a[1], d1 = a[2];
        s.add_clause({sel, sat_not(d0), y});
        s.add_clause({sel, d0, sat_not(y)});
        s.add_clause({sat_not(sel), sat_not(d1), y});
        s.add_clause({sat_not(sel), d1, sat_not(y)});
        s.add_clause({sat_not(d0), sat_not(d1), y});
        s.add_clause({d0, d1, sat_not(y)});
        return;
      }
    }
  }
  static void xor2(SatSolver& s, SatLit z, SatLit p, SatLit q) {
    s.add_clause({sat_not(z), p, q});
    s.add_clause({sat_not(z), sat_not(p), sat_not(q)});
    s.add_clause({z, sat_not(p), q});
    s.add_clause({z, p, sat_not(q)});
  }

  const Netlist& nl_;
  HeldInputs held_;
  std::vector<char> is_obs_, in_cone_, in_sup_;
  std::vector<std::uint32_t> gv_, fv_, dv_;
  std::vector<GateId> cone_, sup_;
  std::vector<std::size_t> source_index_;
  std::size_t width_ = 0;
};

SatTestGenerator::SatTestGenerator(const Netlist& nl, const HeldInputs& hold)
    : impl_(std::make_shared<SatAtpg>(nl, hold)) {}
PodemResult SatTestGenerator::generate(const Fault& f, std::uint64_t conflict_limit) {
  return impl_->generate(f, conflict_limit);
}

// ---------------------------------------------------------------------------

namespace {

// Packs up to 64 cubes into simulation words (one per source).
void pack(const std::vector<TestCube>& cubes, std::size_t lo, std::size_t n, std::size_t pis, std::size_t flops,
          std::vector<Word>& pi, std::vector<Word>& st) {
  pi.assign(pis, 0);
  st.assign(flops, 0);
  for (std::size_t k = 0; k < n; ++k) {
    const TestCube& c = cubes[lo + k];
    for (std::size_t i = 0; i < pis; ++i)
      if (c[i] == 1) pi[i] |= Word{1} << k;
    for (std::size_t i = 0; i < flops; ++i)
      if (c[pis + i] == 1) st[i] |= Word{1} << k;
  }
}

Word valid_mask(std::size_t n) { return n >= 64 ? kAllOnes : (Word{1} << n) - 1; }

}  // namespace

AtpgResult run_atpg(const Netlist& nl, const AtpgConfig& cfg) {
  AtpgResult res;
  res.fault_list = cfg.fault_list ? cfg.fault_list(nl)
                   : cfg.pins     ? build_pin_fault_list(nl, *cfg.pins)
                                  : build_fault_list(nl, true);
  const FaultList& fl = res.fault_list;
  const std::size_t nf = fl.faults.size();
  res.faults = nf;
  res.uncollapsed = fl.uncollapsed;
  res.status.assign(nf, AtpgOutcome::Aborted);
  const std::size_t pis = nl.inputs().size(), nflops = nl.flops().size(), width = pis + nflops;
  std::mt19937_64 rng(cfg.seed);
  HeldInputs hold;
  std::vector<std::pair<std::size_t, bool>> held_pos;  // cube position, value
  for (const auto& [name, v] : cfg.hold) {
    const GateId g = nl.find(name);
    if (g == kNoGate || nl.gate(g).type != GateType::Input)
      throw NetlistError("cannot hold '" + name + "': not an input of " + nl.name);
    hold.emplace_back(g, v);
    for (std::size_t i = 0; i < pis; ++i)
      if (nl.inputs()[i] == g) held_pos.emplace_back(i, v);
  }

  FaultSimulator sim(nl, fl, cfg.threads);
  std::vector<TestCube> patterns;
  std::vector<Word> pi, st;

  // 0. Tests from a plugin, kept when they are the first to detect a fault.
  if (cfg.seed_patterns) {
    std::vector<TestCube> seeds = cfg.seed_patterns(nl, fl);
    for (const auto& c : seeds)
      if (c.size() != width)
        throw NetlistError("seed pattern has " + std::to_string(c.size()) + " values, expected " +
                           std::to_string(width) + " (inputs then flops)");
    for (std::size_t b = 0; b < seeds.size() && sim.detected() < nf; b += 64) {
      const std::size_t n = std::min<std::size_t>(64, seeds.size() - b);
      for (std::size_t k = b; k < b + n; ++k) {
        for (auto& v : seeds[k])
          if (v < 0) v = static_cast<std::int8_t>(rng() & 1);
        for (const auto& [i, v] : held_pos) seeds[k][i] = v;
      }
      pack(seeds, b, n, pis, nflops, pi, st);
      const std::size_t base = sim.patterns_simulated();
      sim.simulate_block(pi, st, valid_mask(n));
      std::vector<char> useful(n, 0);
      for (std::size_t i = 0; i < nf; ++i) {
        const auto p = sim.first_detection(i);
        if (p >= static_cast<std::int64_t>(base) && p < static_cast<std::int64_t>(base + n)) useful[p - base] = 1;
      }
      for (std::size_t k = 0; k < n; ++k)
        if (useful[k]) patterns.push_back(seeds[b + k]);
    }
  }
  res.seed_patterns_kept = patterns.size();

  // 1. Random patterns, keeping only those that are the first to detect a fault.
  if (cfg.random_patterns) {
    std::size_t idle = 0;
    for (std::size_t done = 0; done < cfg.random_patterns && sim.detected() < nf && idle < cfg.random_patience;) {
      const std::size_t n = std::min<std::size_t>(64, cfg.random_patterns - done);
      std::vector<TestCube> block(n, TestCube(width));
      pi.assign(pis, 0);
      st.assign(nflops, 0);
      for (auto& w : pi) w = rng();
      for (auto& w : st) w = rng();
      for (const auto& [i, v] : held_pos) pi[i] = v ? kAllOnes : 0;
      for (std::size_t k = 0; k < n; ++k) {
        for (std::size_t i = 0; i < pis; ++i) block[k][i] = static_cast<std::int8_t>(pi[i] >> k & 1);
        for (std::size_t i = 0; i < nflops; ++i) block[k][pis + i] = static_cast<std::int8_t>(st[i] >> k & 1);
      }
      const std::size_t base = sim.patterns_simulated();
      const std::size_t got = sim.simulate_block(pi, st, valid_mask(n));
      idle = got ? 0 : idle + 1;
      std::vector<char> useful(n, 0);
      for (std::size_t i = 0; i < nf; ++i) {
        const auto p = sim.first_detection(i);
        if (p >= static_cast<std::int64_t>(base) && p < static_cast<std::int64_t>(base + n)) useful[p - base] = 1;
      }
      for (std::size_t k = 0; k < n; ++k)
        if (useful[k]) patterns.push_back(block[k]);
      done += n;
    }
  }
  res.random_patterns_kept = patterns.size() - res.seed_patterns_kept;

  // 2. PODEM for every fault still undetected, each test grown by dynamic
  // compaction. Tests are fault-simulated (one at a time with merging, else in
  // blocks of 64), and each must detect every fault it was built for.
  Podem podem(nl, cfg.learning, hold);
  res.learned = podem.learned();
  PodemConfig pc;
  pc.backtrack_limit = cfg.backtrack_limit;
  pc.learning = cfg.learning;
  std::vector<TestCube> pending;
  std::vector<std::size_t> targets;
  // Faults some pending (not yet simulated) test is meant to detect.
  std::vector<char> claimed(nf, 0);
  // Dynamic compaction: grow cube c (made for fault `primary`) with more
  // undetected faults, each found by PODEM inside c's don't-care bits. Every
  // fault added becomes a target that the fault simulation checks.
  // With merging, simulate each test at once, so the next one never targets a
  // fault the last one's X fill already caught.
  const std::size_t flush_at = cfg.merge_tries ? 1 : 64;
  PodemConfig mc = pc;
  mc.backtrack_limit = cfg.merge_backtracks;
  auto grow = [&](TestCube& c, std::size_t primary) {
    targets.push_back(primary);
    claimed[primary] = 1;
    if (!cfg.merge_tries) return;
    std::size_t tries = 0;
    for (std::size_t j = 0; j < nf && tries < cfg.merge_tries; ++j) {
      const std::size_t k = (primary + 1 + j) % nf;
      if (claimed[k] || sim.status(k) == FaultStatus::Detected || res.status[k] == AtpgOutcome::Redundant) continue;
      ++tries;
      mc.fixed = &c;
      const auto r = podem.generate(fl.faults[k], mc);
      res.backtracks += r.backtracks;
      if (r.outcome != AtpgOutcome::Detected) continue;
      c = r.cube;
      targets.push_back(k);
      claimed[k] = 1;
      ++res.merged;
    }
    res.merge_tries += tries;
  };
  auto flush = [&] {
    if (pending.empty()) return;
    pack(pending, 0, pending.size(), pis, nflops, pi, st);
    sim.simulate_block(pi, st, valid_mask(pending.size()));
    for (std::size_t k = 0; k < targets.size(); ++k)
      if (sim.status(targets[k]) != FaultStatus::Detected)
        res.errors.push_back("pattern for " + describe(nl, fl.faults[targets[k]]) + " does not detect it");
    patterns.insert(patterns.end(), pending.begin(), pending.end());
    res.deterministic_patterns += pending.size();
    for (std::size_t t : targets) claimed[t] = 0;
    pending.clear();
    targets.clear();
  };
  std::vector<std::size_t> order;
  if (cfg.fault_order) {
    std::vector<char> detected(nf, 0);
    for (std::size_t i = 0; i < nf; ++i) detected[i] = sim.status(i) == FaultStatus::Detected;
    std::vector<char> seen(nf, 0);
    for (const std::size_t i : cfg.fault_order(nl, fl, detected))
      if (i < nf && !seen[i]) seen[i] = 1, order.push_back(i);
    for (std::size_t i = 0; i < nf; ++i)
      if (!seen[i]) order.push_back(i);
  } else {
    order.resize(nf);
    for (std::size_t i = 0; i < nf; ++i) order[i] = i;
  }
  for (const std::size_t i : order) {
    if (sim.status(i) == FaultStatus::Detected || claimed[i]) continue;
    const auto r = podem.generate(fl.faults[i], pc);
    res.backtracks += r.backtracks;
    if (r.outcome == AtpgOutcome::Redundant) {
      res.status[i] = AtpgOutcome::Redundant;
      continue;
    }
    if (r.outcome == AtpgOutcome::Aborted) continue;
    TestCube c = r.cube;
    grow(c, i);
    for (auto& v : c)
      if (v < 0) v = static_cast<std::int8_t>(rng() & 1);
    pending.push_back(std::move(c));
    if (pending.size() >= flush_at) flush();
  }
  flush();
  // 3. SAT for the faults PODEM aborted (and no pattern has detected since).
  if (cfg.sat_conflicts) {
    SatTestGenerator sat(nl, hold);
    for (std::size_t i = 0; i < nf; ++i) {
      if (sim.status(i) == FaultStatus::Detected || claimed[i] || res.status[i] == AtpgOutcome::Redundant) continue;
      const auto r = sat.generate(fl.faults[i], cfg.sat_conflicts);
      ++res.sat_calls;
      if (r.outcome == AtpgOutcome::Redundant) {
        res.status[i] = AtpgOutcome::Redundant;
        ++res.sat_redundant;
        continue;
      }
      if (r.outcome == AtpgOutcome::Aborted) continue;
      ++res.sat_detected;
      TestCube c = r.cube;
      grow(c, i);
      for (auto& v : c)
        if (v < 0) v = static_cast<std::int8_t>(rng() & 1);
      pending.push_back(std::move(c));
      if (pending.size() >= flush_at) flush();
    }
    flush();
  }
  // Faults that a later pattern detected after PODEM gave up on them.
  for (std::size_t i = 0; i < nf; ++i)
    if (sim.status(i) == FaultStatus::Detected) res.status[i] = AtpgOutcome::Detected;

  // 4. Reverse-order compaction: replay the patterns newest first and keep only
  // those that detect something new.
  if (cfg.compact && !patterns.empty()) {
    FaultSimulator again(nl, fl, cfg.threads);
    std::vector<TestCube> rev(patterns.rbegin(), patterns.rend()), kept;
    for (std::size_t lo = 0; lo < rev.size(); lo += 64) {
      const std::size_t n = std::min<std::size_t>(64, rev.size() - lo);
      pack(rev, lo, n, pis, nflops, pi, st);
      const std::size_t base = again.patterns_simulated();
      again.simulate_block(pi, st, valid_mask(n));
      std::vector<char> useful(n, 0);
      for (std::size_t i = 0; i < nf; ++i) {
        const auto p = again.first_detection(i);
        if (p >= static_cast<std::int64_t>(base) && p < static_cast<std::int64_t>(base + n)) useful[p - base] = 1;
      }
      for (std::size_t k = 0; k < n; ++k)
        if (useful[k]) kept.push_back(rev[lo + k]);
    }
    if (again.detected() != sim.detected())
      res.errors.push_back("compaction changed the number of detected faults");
    patterns.assign(kept.rbegin(), kept.rend());
  }

  res.patterns = std::move(patterns);
  for (std::size_t i = 0; i < nf; ++i) {
    switch (res.status[i]) {
      case AtpgOutcome::Detected: ++res.detected; res.detected_uncollapsed += fl.weight[i]; break;
      case AtpgOutcome::Redundant: ++res.redundant; res.redundant_uncollapsed += fl.weight[i]; break;
      case AtpgOutcome::Aborted: ++res.aborted; break;
    }
  }
  return res;
}

FaultClasses classify_faults(const Netlist& nl, const AtpgResult& r, const AtpgConfig& cfg,
                             const std::vector<char>& chain_credit, const std::vector<char>& on_chain) {
  FaultClasses c;
  const FaultList& fl = r.fault_list;
  std::unique_ptr<SatTestGenerator> free_sat;  // no held inputs
  for (std::size_t i = 0; i < fl.faults.size(); ++i) {
    const std::size_t w = fl.weight[i];
    if (r.status[i] == AtpgOutcome::Detected || (i < chain_credit.size() && chain_credit[i])) { c.ds += w; continue; }
    if (r.status[i] == AtpgOutcome::Aborted) { c.nd += w; continue; }
    if (cfg.hold.empty()) { c.ud += w; continue; }
    if (!free_sat) free_sat = std::make_unique<SatTestGenerator>(nl);
    const auto o = free_sat->generate(fl.faults[i], cfg.sat_conflicts ? cfg.sat_conflicts : 10000).outcome;
    (o == AtpgOutcome::Redundant ? c.ud : c.au) += w;
  }
  c.ud += fl.tied + fl.unused;
  c.nd += fl.unmodeled;
  for (GateId f : fl.clock_pins) (f < on_chain.size() && on_chain[f] ? c.di : c.nd) += 2;
  return c;
}

void write_patterns(std::ostream& out, const Netlist& nl, const std::vector<TestCube>& patterns) {
  out << "# rithereal test patterns for " << nl.name << " (full scan, stuck-at)\n";
  out << "# " << patterns.size() << " patterns; columns: inputs, then scan cells\n";
  out << "# inputs:";
  for (GateId i : nl.inputs()) out << " " << nl.gate(i).name;
  out << "\n# scan cells:";
  for (GateId i : nl.flops()) out << " " << nl.gate(i).name;
  out << "\n";
  for (const auto& p : patterns) {
    for (std::size_t i = 0; i < p.size(); ++i) {
      if (i == nl.inputs().size()) out << ' ';
      out << (p[i] < 0 ? 'X' : char('0' + p[i]));
    }
    out << "\n";
  }
}

}  // namespace rith
