// SPDX-License-Identifier: Apache-2.0
// Deterministic test generation for single stuck-at faults, full-scan view.
//
// The engine is PODEM (Goel, "An implicit enumeration algorithm to generate
// tests for combinational logic circuits", IEEE Trans. Computers, 1981):
//
//   loop
//     if the fault effect reaches an output or flop input: success
//     if the test is no longer possible (fault site at the stuck value, empty
//         D-frontier, or no X-path from it): backtrack
//     else: objective -> backtrace to an unassigned input -> assign, imply
//   backtrack: flip the newest decision not yet flipped, dropping later ones;
//     when none is left the fault is redundant.
//
// Decisions are made only on primary inputs and scan flops. Implication is
// three-valued simulation of the good and the faulty machine together, so a
// value pair (1, 0) is D and (0, 1) is D'. Backtrace is guided by SCOAP, as in
// Goel's paper: when every input must be set, go to the hardest one first;
// when any one input will do, go to the easiest.
//
// On top of plain PODEM, three SOCRATES ideas (Schulz, Trischler and Sarfert,
// "SOCRATES: a highly efficient automatic test pattern generation system",
// IEEE TCAD, 1988) prune the search. All three only ever derive values that
// every test must have, so they never lose a test:
//   - Static learning, once per netlist: for each net n and value v, direct
//     implication finds what n = v forces; where it forces m = w and the
//     opposite value at m implies nothing directly (an AND output 0, an OR
//     output 1), the contrapositive m = !w => n = !v is recorded.
//   - Static unique sensitization, once per fault: the fault must be excited,
//     and every gate that all paths from the fault to an output pass through
//     (its post-dominators) needs non-controlling values on the side inputs the
//     fault cannot reach.
//   - Dynamic unique sensitization, at each step: the same for the gates every
//     path from the current D-frontier passes through.
// These necessary assignments are closed under direct (forward and backward)
// and learned implications. A conflict proves the fault redundant (before any
// decision) or forces a backtrack; open necessary assignments become the next
// objectives, hardest first.
//
// Choices the paper leaves open, and how they are made here:
//   - D-frontier gate: the one with an X-path whose output has the lowest SCOAP
//     observability (CO), ties broken by gate id.
//   - XOR/XNOR backtrace: the easiest-to-control unassigned input.
//   - Learning keeps at most 1000 implied values per net and value, and at most
//     8 x (number of gates) in total; unique sensitization is applied at AND, NAND, OR and
//     NOR gates (not XOR or MUX, where no side value is forced).
//   - A second value is tried for a decision exactly once (complete search);
//     `backtrack_limit` bounds the number of flips, after which the fault is
//     reported as aborted rather than redundant.
#pragma once

#include <cstdint>
#include <functional>
#include <iosfwd>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "rith/fault.hpp"
#include "rith/netlist.hpp"
#include "rith/testability.hpp"

namespace rith {

// One test: a value per primary input (nl.inputs() order) then per flop
// (nl.flops() order, the scan-in state): 0, 1, or -1 for don't care.
using TestCube = std::vector<std::int8_t>;

enum class AtpgOutcome : std::uint8_t { Detected, Redundant, Aborted };
std::string_view to_string(AtpgOutcome o);

struct PodemConfig {
  std::size_t backtrack_limit = 1000;  // 0 = no limit (a complete search)
  bool trace = false;                  // record each step in PodemResult::trace
  // SOCRATES-style search pruning: necessary assignments from static and
  // dynamic unique sensitization, closed under direct and learned implications.
  // false gives plain PODEM.
  bool learning = true;
  // Dynamic compaction: the sources this cube specifies are fixed, and the
  // search may only set its X positions. With a fixed cube a failed search
  // proves nothing about the fault, so it is reported as Aborted, never
  // Redundant. Must have one entry per source (inputs then flops).
  const TestCube* fixed = nullptr;
};

// n = v implies m = w, for every input assignment (found by static learning).
struct LearnedImplication {
  GateId n;
  bool v;
  GateId m;
  bool w;
};

struct PodemResult {
  AtpgOutcome outcome = AtpgOutcome::Aborted;
  TestCube cube;  // valid when Detected
  std::size_t decisions = 0, backtracks = 0;
  std::vector<std::string> trace;
};

// Inputs held at a fixed value in every pattern: scan enable off in capture,
// resets inactive, test-mode pins. Neither engine decides on them, and the
// cubes they return carry the held values.
using HeldInputs = std::vector<std::pair<GateId, bool>>;

class Podem {
 public:
  // `learning` runs SOCRATES static learning once, up front.
  explicit Podem(const Netlist& nl, bool learning = true, const HeldInputs& hold = {});
  PodemResult generate(const Fault& f, const PodemConfig& cfg = {});
  const Netlist& netlist() const { return nl_; }
  std::size_t learned() const;
  std::vector<LearnedImplication> learned_implications() const;

 private:
  struct Impl;
  const Netlist& nl_;
  std::shared_ptr<Impl> impl_;
};

// SAT-based test generation for one fault (Larrabee 1992, with TEGUS-style
// active-path variables), using rith's own CDCL solver. Exact: Redundant is a
// proof, Aborted only when the conflict limit is reached. backtracks holds the
// solver's conflict count.
class SatAtpg;
class SatTestGenerator {
 public:
  explicit SatTestGenerator(const Netlist& nl, const HeldInputs& hold = {});
  PodemResult generate(const Fault& f, std::uint64_t conflict_limit = 0);

 private:
  std::shared_ptr<SatAtpg> impl_;
};

// ---- the whole flow ----
struct AtpgConfig {
  // Random phase first; 0 (the default) skips it. Random patterns detect easy
  // faults fast but leave many patterns; dynamic compaction does better alone.
  std::size_t random_patterns = 0;
  std::size_t random_patience = 8;     // stop the random phase after this many useless blocks of 64
  std::size_t backtrack_limit = 1000;
  bool compact = true;                 // reverse-order fault simulation drops useless patterns
  // Dynamic compaction: after each new test, PODEM tries to detect up to this
  // many more undetected faults inside the test's don't-care bits, before X
  // fill. 0 turns it off (one fault per test).
  std::size_t merge_tries = 200;
  std::size_t merge_backtracks = 20;   // PODEM backtrack limit for each of those tries
  bool learning = true;                // SOCRATES-style learning and unique sensitization
  std::uint64_t sat_conflicts = 10000; // SAT for faults PODEM aborts, per fault; 0 = no SAT
  std::uint64_t seed = 1;              // random phase and X fill
  unsigned threads = 0;                // fault simulation threads
  std::map<std::string, bool> hold;    // inputs held at a value in every pattern (see HeldInputs)
  // Faults on these cell pins only (build_pin_fault_list), as TetraMAX and
  // Tessent count them; null = every net (build_fault_list).
  const std::vector<CellPin>* pins = nullptr;
  // Research hooks (filled by plugins, see plugin.hpp); each may be empty.
  // fault_list: builds the fault list, instead of `pins` or every net.
  std::function<FaultList(const Netlist&)> fault_list;
  // seed_patterns: tests fault-simulated before the random phase; -1 bits are
  // filled at random and held inputs forced. Those that detect a new fault are kept.
  std::function<std::vector<TestCube>(const Netlist&, const FaultList&)> seed_patterns;
  // fault_order: the order PODEM targets faults in (indices into the fault
  // list), given the faults detected so far. Faults left out follow in list order.
  std::function<std::vector<std::size_t>(const Netlist&, const FaultList&, const std::vector<char>& detected)>
      fault_order;
};

struct AtpgResult {
  std::vector<TestCube> patterns;  // fully specified (X filled), in application order
  std::size_t faults = 0;          // collapsed
  std::size_t detected = 0, redundant = 0, aborted = 0;
  std::size_t uncollapsed = 0, detected_uncollapsed = 0, redundant_uncollapsed = 0;
  std::size_t seed_patterns_kept = 0;    // from AtpgConfig::seed_patterns, before compaction
  std::size_t random_patterns_kept = 0;  // of `patterns`, before compaction
  std::size_t deterministic_patterns = 0;
  std::size_t merge_tries = 0, merged = 0;  // dynamic compaction: faults tried, faults added to a test
  std::size_t backtracks = 0;
  std::size_t learned = 0;           // implications found by static learning
  std::size_t sat_calls = 0, sat_detected = 0, sat_redundant = 0;  // the SAT stage
  std::vector<AtpgOutcome> status;   // per collapsed fault, after the run
  std::vector<std::string> errors;   // internal inconsistencies (should stay empty)
  FaultList fault_list;
  double coverage() const { return uncollapsed ? double(detected_uncollapsed) / double(uncollapsed) : 1.0; }
  // Detected or proved redundant, over all faults.
  double efficiency() const {
    return uncollapsed ? double(detected_uncollapsed + redundant_uncollapsed) / double(uncollapsed) : 1.0;
  }
};

AtpgResult run_atpg(const Netlist& nl, const AtpgConfig& cfg = {});

// Fault classes as TetraMAX reports them, counted in uncollapsed faults:
//   DS  detected by simulation: a capture pattern, or the chain test;
//   DI  detected by implication: the clock pin of a cell on a traced scan chain
//       (if it were stuck, shifting would fail);
//   UD  undetectable: proved redundant without any held input, on a tie-off,
//       or in logic no output or flop can see;
//   AU  ATPG untestable: proved untestable only because of the held inputs
//       (--tie, scan enable off), or not proved either way after the hold;
//   ND  not detected: aborted, or a pin the gate model leaves out.
// Test coverage is (DS + DI) / (all - UD), TetraMAX's default; fault coverage
// is (DS + DI) / all.
struct FaultClasses {
  std::size_t ds = 0, di = 0, ud = 0, au = 0, nd = 0;
  std::size_t total() const { return ds + di + ud + au + nd; }
  double test_coverage() const { return total() > ud ? double(ds + di) / double(total() - ud) : 1.0; }
  double fault_coverage() const { return total() ? double(ds + di) / double(total()) : 1.0; }
};

// `chain_credit` (per collapsed fault, may be empty) marks faults the chain test
// detects; `on_chain` (per gate, may be empty) marks flops on a traced chain.
// Faults the run proved redundant under held inputs are checked again by SAT
// without them, at `sat_conflicts` per fault, to split UD from AU.
FaultClasses classify_faults(const Netlist& nl, const AtpgResult& r, const AtpgConfig& cfg,
                             const std::vector<char>& chain_credit = {}, const std::vector<char>& on_chain = {});

// Plain-text patterns: a header naming the inputs and scan cells, then one
// line of 0/1 per pattern.
void write_patterns(std::ostream& out, const Netlist& nl, const std::vector<TestCube>& patterns);

}  // namespace rith
