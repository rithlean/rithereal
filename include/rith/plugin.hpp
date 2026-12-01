// SPDX-License-Identifier: Apache-2.0
// The plugin API: how a research method gets into rith without touching rith.
//
// A plugin is a shared library (.so / .dylib / .dll) with one entry point,
// written with the RITH_PLUGIN macro below. When rith loads it, the entry point
// fills a Registry with what the plugin offers:
//
//   TpiMethod        chooses test points; rith inserts them (basic gates or
//                    library cells), checks mission mode and fault-simulates
//                    before and after.            rith tpi -method NAME
//   AtpgHeuristic    the order in which PODEM targets faults, and/or tests to
//                    try before PODEM (weighted random, BIST, a model's guess).
//                                                 rith atpg -heuristic NAME
//   FaultListMethod  which stuck-at faults count. rith atpg -faults NAME
//   commands and `rith run` steps, as cli::CommandSpec / cli::FlowStep.
//
// Methods declare their parameters; users set them with -param NAME=VALUE.
// Plugins are loaded with `rith --plugin FILE ...`, the `plugin FILE` command
// in the shell and in scripts, or the RITH_PLUGINS environment variable (a
// list of files, separated by ':' or ';' on Windows).
//
// Every slot takes and returns plain data (a Netlist, test points, fault
// indices, test cubes), so the same slots can later be filled from Python.
// rith's own methods (the COP-greedy TPI) are registered through the same
// registry; nothing distinguishes them from a plugin's.
//
// Compatibility: a plugin is C++ compiled against these headers, so it must be
// built with the same compiler family and rith version it runs with (as with
// Yosys plugins). The entry point carries kApiVersion and an ABI tag, and rith
// refuses a plugin whose numbers differ, with a message rather than a crash.
#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <vector>

#include "rith/atpg.hpp"
#include "rith/cli.hpp"
#include "rith/fault.hpp"
#include "rith/netlist.hpp"
#include "rith/tpi.hpp"

namespace rith::plugin {

// Raised whenever a slot's interface changes in a way old plugins would not survive.
inline constexpr int kApiVersion = 1;

// The C++ library a plugin was built with must match rith's.
#if defined(_MSC_VER)
#define RITH_PLUGIN_ABI "msvc"
#elif defined(_LIBCPP_VERSION)
#define RITH_PLUGIN_ABI "libc++"
#elif defined(__GLIBCXX__) && defined(_GLIBCXX_USE_CXX11_ABI) && _GLIBCXX_USE_CXX11_ABI
#define RITH_PLUGIN_ABI "libstdc++-cxx11"
#elif defined(__GLIBCXX__)
#define RITH_PLUGIN_ABI "libstdc++-old"
#else
#define RITH_PLUGIN_ABI "unknown"
#endif

// ---- parameters ----
// A parameter a method accepts, shown by `rith plugins` and `rith help`.
struct Param {
  std::string name;   // "spacing"
  std::string value;  // placeholder, e.g. "N"
  std::string help;
  std::string def;    // default, for the help text
};

// The values given with -param NAME=VALUE. Getters throw cli::UsageError on a
// value of the wrong form.
class Params {
 public:
  Params() = default;
  explicit Params(std::map<std::string, std::string> values) : values_(std::move(values)) {}
  bool has(const std::string& name) const { return values_.count(name) != 0; }
  std::string text(const std::string& name, const std::string& fallback = "") const;
  long long integer(const std::string& name, long long fallback) const;
  double number(const std::string& name, double fallback) const;
  // 1/0, true/false, yes/no, on/off; NAME alone (empty value) is true.
  bool flag(const std::string& name, bool fallback = false) const;
  const std::map<std::string, std::string>& values() const { return values_; }

 private:
  std::map<std::string, std::string> values_;
};

// What every method gets besides its inputs.
struct Context {
  Params params;
  std::uint64_t seed = 1;
  unsigned threads = 0;  // 0 = all hardware threads
  // Text output: one line per call (the command's --quiet applies). May be empty.
  std::function<void(const std::string&)> log;
  // The method's own results, reported under "plugin" in the command's JSON
  // report. Always valid inside a call from rith.
  cli::Json* report = nullptr;

  void print(const std::string& line) const {
    if (log) log(line);
  }
};

// ---- test point insertion ----
struct TpiRequest {
  const Netlist* netlist = nullptr;  // full-scan view, finalized
  std::size_t max_points = 16;       // return at most this many
  std::size_t patterns = 32768;      // the random-pattern budget the points are for
  bool observe = true, control = true;  // kinds the user allows
  // Per gate: 1 where a test point may go (a real net, not a clock, input or
  // constant, not inside a library cell). Points elsewhere are refused.
  std::vector<char> candidates;
  bool may_use(GateId g) const { return g < candidates.size() && candidates[g]; }
};

struct TpiMethod {
  std::string name;     // used with -method NAME
  std::string summary;  // one line
  std::string details;  // paragraph, may be empty
  std::vector<Param> params;
  // Returns the chosen points, best first. rith checks them, inserts them and
  // reports the expected escapes (COP cost) after each one, as for its own method.
  std::function<std::vector<TestPoint>(const TpiRequest&, Context&)> select;
};

// ---- ATPG heuristics ----
struct AtpgHeuristic {
  std::string name;
  std::string summary;
  std::string details;
  std::vector<Param> params;
  // Optional. The order PODEM targets faults in (indices into the fault list).
  // `detected` marks faults the earlier phases already caught. Faults left out
  // are targeted afterwards, in list order; repeats are ignored.
  std::function<std::vector<std::size_t>(const Netlist&, const FaultList&, const std::vector<char>& detected,
                                         Context&)>
      order_faults;
  // Optional. Tests fault-simulated before the random phase and PODEM, one
  // value per input then per flop (nl.inputs(), nl.flops()); -1 bits are
  // filled at random and held inputs forced. Those that detect a new fault are kept.
  std::function<std::vector<TestCube>(const Netlist&, const FaultList&, Context&)> seed_patterns;
};

// ---- fault lists ----
struct FaultListMethod {
  std::string name;  // not "nets" or "pins", which are built in
  std::string summary;
  std::string details;
  std::vector<Param> params;
  // Faults with their weights (uncollapsed faults each one stands for). rith
  // recomputes `uncollapsed` as the sum of the weights.
  std::function<FaultList(const Netlist&, Context&)> build;
};

// ---- the registry a plugin fills ----
class Registry {
 public:
  explicit Registry(std::string owner) : owner_(std::move(owner)) {}
  // Each throws std::runtime_error if the name is taken.
  void add_tpi_method(TpiMethod m);
  void add_atpg_heuristic(AtpgHeuristic h);
  void add_fault_list(FaultListMethod f);
  void add_command(cli::CommandSpec c);
  void add_flow_step(cli::FlowStep s);
  const std::string& owner() const { return owner_; }
  const std::vector<std::string>& added() const { return added_; }  // "tpi method X", ...

 private:
  std::string owner_;
  std::vector<std::string> added_;
};

// What a plugin's entry point returns. Plain C layout: rith reads the first
// two fields before trusting anything else.
struct Descriptor {
  int api_version;
  const char* abi;
  const char* name;
  const char* version;
  const char* description;
  void (*init)(Registry&);
};

struct PluginInfo {
  std::string name, version, description;
  std::string file;  // empty: linked into the program
  std::vector<std::string> provides;
};

// ---- lookup (built-in methods included) ----
const std::vector<TpiMethod>& tpi_methods();
const std::vector<AtpgHeuristic>& atpg_heuristics();
const std::vector<FaultListMethod>& fault_list_methods();
const TpiMethod* find_tpi_method(const std::string& name);
const AtpgHeuristic* find_atpg_heuristic(const std::string& name);
const FaultListMethod* find_fault_list_method(const std::string& name);
const std::vector<PluginInfo>& plugins();
// Who registered a method: a plugin's name, or "built-in".
std::string owner_of(const std::string& kind_and_name);

inline const char* default_tpi_method() { return "greedy"; }

// Loads a plugin file and runs its entry point. Loading the same file twice
// does nothing. Throws std::runtime_error with a readable message.
const PluginInfo& load(const std::string& path);
// Registers a plugin linked into the program (tests, a static build).
const PluginInfo& load_static(const Descriptor& d);
// Loads every file named in RITH_PLUGINS (once per process).
void load_from_environment();

// ---- used by the commands (and by bindings) ----
// Checks the points a method returned against the request; throws
// std::runtime_error naming the first bad point.
void check_test_points(const TpiRequest& req, const std::vector<TestPoint>& points, const std::string& method);
// Gates where a test point may go: no inputs, constants, clock nets, and
// within `allowed` when it is not empty.
std::vector<char> tpi_candidates(const Netlist& nl, const std::vector<char>& allowed = {});
// Fills AtpgConfig's hooks from a heuristic and a fault list method (either may be null).
void apply_to_atpg(AtpgConfig& cfg, const AtpgHeuristic* h, const FaultListMethod* f, const Context& ctx);
// Unknown -param names for the given methods (empty when all are known).
std::vector<std::string> unknown_params(const Params& p, const std::vector<const std::vector<Param>*>& declared);

}  // namespace rith::plugin

#if defined(_WIN32)
#define RITH_PLUGIN_EXPORT __declspec(dllexport)
#else
#define RITH_PLUGIN_EXPORT __attribute__((visibility("default")))
#endif

// The entry point of a plugin:
//
//   RITH_PLUGIN("my-tpi", "0.1", "TPI from my paper") {
//     registry.add_tpi_method({...});
//   }
#define RITH_PLUGIN(NAME, VERSION, DESCRIPTION)                                                       \
  static void rith_plugin_init_(::rith::plugin::Registry& registry);                                  \
  extern "C" RITH_PLUGIN_EXPORT const ::rith::plugin::Descriptor* rith_plugin_descriptor() {          \
    static const ::rith::plugin::Descriptor d{::rith::plugin::kApiVersion, RITH_PLUGIN_ABI, NAME, VERSION, \
                                              DESCRIPTION, &rith_plugin_init_};                       \
    return &d;                                                                                        \
  }                                                                                                   \
  static void rith_plugin_init_([[maybe_unused]] ::rith::plugin::Registry& registry)
