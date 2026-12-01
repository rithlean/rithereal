// SPDX-License-Identifier: Apache-2.0
// The plugin registry and loader (see include/rith/plugin.hpp), rith's own
// methods registered through it, and the `plugin` / `plugins` commands.
#include "rith/plugin.hpp"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstdlib>
#include <filesystem>
#include <set>
#include <sstream>
#include <stdexcept>

#include "internal.hpp"
#include "rith/testability.hpp"

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <dlfcn.h>
#endif

namespace rith::plugin {

// ---- Params ----
std::string Params::text(const std::string& name, const std::string& fallback) const {
  const auto it = values_.find(name);
  return it == values_.end() ? fallback : it->second;
}

long long Params::integer(const std::string& name, long long fallback) const {
  const auto it = values_.find(name);
  if (it == values_.end()) return fallback;
  const std::string& v = it->second;
  char* end = nullptr;
  errno = 0;
  const long long x = std::strtoll(v.c_str(), &end, 10);
  if (v.empty() || *end || errno) throw cli::UsageError("-param " + name + " expects a whole number, got '" + v + "'");
  return x;
}

double Params::number(const std::string& name, double fallback) const {
  const auto it = values_.find(name);
  if (it == values_.end()) return fallback;
  const std::string& v = it->second;
  char* end = nullptr;
  errno = 0;
  const double x = std::strtod(v.c_str(), &end);
  if (v.empty() || *end || errno) throw cli::UsageError("-param " + name + " expects a number, got '" + v + "'");
  return x;
}

bool Params::flag(const std::string& name, bool fallback) const {
  const auto it = values_.find(name);
  if (it == values_.end()) return fallback;
  std::string v = it->second;
  std::transform(v.begin(), v.end(), v.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  if (v.empty() || v == "1" || v == "true" || v == "yes" || v == "on") return true;
  if (v == "0" || v == "false" || v == "no" || v == "off") return false;
  throw cli::UsageError("-param " + name + " expects 1/0, true/false, yes/no or on/off, got '" + it->second + "'");
}

// ---- the registry ----
namespace {

struct Store {
  std::vector<TpiMethod> tpi;
  std::vector<AtpgHeuristic> heuristics;
  std::vector<FaultListMethod> fault_lists;
  std::vector<PluginInfo> plugins;
  std::map<std::string, std::string> owner;  // "tpi method X" -> plugin name
  std::set<std::string> files;               // canonical paths already loaded
  bool env_loaded = false;
};
void add_builtins(Store& s);
Store& store() {
  static Store s;
  static bool init = false;
  if (!init) {
    init = true;
    add_builtins(s);
  }
  return s;
}

void claim(const std::string& owner, const std::string& what, std::vector<std::string>& added) {
  auto& o = store().owner;
  if (const auto it = o.find(what); it != o.end())
    throw std::runtime_error(what + " is already registered by " + it->second);
  o[what] = owner;
  added.push_back(what);
}

void check_name(const std::string& kind, const std::string& name) {
  if (name.empty()) throw std::runtime_error(kind + " with an empty name");
  for (const char c : name)
    if (!(std::isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '_' || c == '.'))
      throw std::runtime_error(kind + " '" + name + "': names use letters, digits, '-', '_' and '.' only");
}

template <class T>
const T* find_in(const std::vector<T>& v, const std::string& name) {
  for (const auto& x : v)
    if (x.name == name) return &x;
  return nullptr;
}

}  // namespace

void Registry::add_tpi_method(TpiMethod m) {
  check_name("tpi method", m.name);
  if (!m.select) throw std::runtime_error("tpi method '" + m.name + "' has no select function");
  claim(owner_, "tpi method " + m.name, added_);
  store().tpi.push_back(std::move(m));
}

void Registry::add_atpg_heuristic(AtpgHeuristic h) {
  check_name("atpg heuristic", h.name);
  if (!h.order_faults && !h.seed_patterns)
    throw std::runtime_error("atpg heuristic '" + h.name + "' has neither order_faults nor seed_patterns");
  claim(owner_, "atpg heuristic " + h.name, added_);
  store().heuristics.push_back(std::move(h));
}

void Registry::add_fault_list(FaultListMethod f) {
  check_name("fault list", f.name);
  if (f.name == "nets" || f.name == "pins") throw std::runtime_error("fault list '" + f.name + "' is built in");
  if (!f.build) throw std::runtime_error("fault list '" + f.name + "' has no build function");
  claim(owner_, "fault list " + f.name, added_);
  store().fault_lists.push_back(std::move(f));
}

void Registry::add_command(cli::CommandSpec c) {
  check_name("command", c.name);
  if (!c.run) throw std::runtime_error("command '" + c.name + "' has no run function");
  if (cli::find_command(c.name)) throw std::runtime_error("command " + c.name + " already exists");
  claim(owner_, "command " + c.name, added_);
  if (c.group.empty()) c.group = "plugins";
  cli::register_command(std::move(c));
}

void Registry::add_flow_step(cli::FlowStep s) {
  check_name("flow step", s.name);
  if (!s.run) throw std::runtime_error("flow step '" + s.name + "' has no run function");
  for (const auto& x : cli::flow_steps())
    if (x.name == s.name) throw std::runtime_error("flow step " + s.name + " already exists");
  claim(owner_, "flow step " + s.name, added_);
  cli::register_flow_step(std::move(s));
}

const std::vector<TpiMethod>& tpi_methods() { return store().tpi; }
const std::vector<AtpgHeuristic>& atpg_heuristics() { return store().heuristics; }
const std::vector<FaultListMethod>& fault_list_methods() { return store().fault_lists; }
const TpiMethod* find_tpi_method(const std::string& name) { return find_in(store().tpi, name); }
const AtpgHeuristic* find_atpg_heuristic(const std::string& name) { return find_in(store().heuristics, name); }
const FaultListMethod* find_fault_list_method(const std::string& name) {
  return find_in(store().fault_lists, name);
}
const std::vector<PluginInfo>& plugins() { return store().plugins; }
std::string owner_of(const std::string& kind_and_name) {
  const auto& o = store().owner;
  const auto it = o.find(kind_and_name);
  return it == o.end() ? "" : it->second;
}

// ---- loading ----
namespace {

const PluginInfo& register_plugin(const Descriptor& d, const std::string& file) {
  const std::string where = file.empty() ? std::string("built-in plugin") : "'" + file + "'";
  if (d.api_version != kApiVersion)
    throw std::runtime_error(where + " was built for plugin API version " + std::to_string(d.api_version) +
                             "; this rith has version " + std::to_string(kApiVersion) + ": rebuild the plugin");
  if (!d.abi || std::string(d.abi) != RITH_PLUGIN_ABI)
    throw std::runtime_error(where + " was built with C++ library '" + (d.abi ? d.abi : "?") + "', rith with '" +
                             RITH_PLUGIN_ABI + "': build both with the same compiler");
  if (!d.name || !*d.name || !d.init) throw std::runtime_error(where + " has no name or no init function");
  for (const auto& p : store().plugins)
    if (p.name == d.name)
      throw std::runtime_error("a plugin named '" + p.name + "' is already loaded" +
                               (p.file.empty() ? "" : " (from " + p.file + ")"));
  Registry reg(d.name);
  try {
    d.init(reg);
  } catch (const std::exception& e) {
    throw std::runtime_error("plugin " + std::string(d.name) + ": " + e.what());
  }
  PluginInfo info;
  info.name = d.name;
  info.version = d.version ? d.version : "";
  info.description = d.description ? d.description : "";
  info.file = file;
  info.provides = reg.added();
  store().plugins.push_back(std::move(info));
  return store().plugins.back();
}

}  // namespace

const PluginInfo& load_static(const Descriptor& d) { return register_plugin(d, ""); }

const PluginInfo& load(const std::string& path) {
  namespace fs = std::filesystem;
  std::error_code ec;
  if (!fs::is_regular_file(path, ec)) throw std::runtime_error("cannot open plugin '" + path + "': no such file");
  const std::string full = fs::weakly_canonical(fs::absolute(path), ec).string();
  for (const auto& p : store().plugins)
    if (p.file == full) return p;
  using Entry = const Descriptor* (*)();
  Entry entry = nullptr;
#if defined(_WIN32)
  HMODULE h = LoadLibraryA(full.c_str());
  if (!h) throw std::runtime_error("cannot load plugin '" + path + "' (error " + std::to_string(GetLastError()) + ")");
  entry = reinterpret_cast<Entry>(reinterpret_cast<void*>(GetProcAddress(h, "rith_plugin_descriptor")));
#else
  void* h = dlopen(full.c_str(), RTLD_NOW | RTLD_LOCAL);
  if (!h) {
    const char* e = dlerror();
    throw std::runtime_error("cannot load plugin '" + path + "': " + (e ? e : "unknown error"));
  }
  entry = reinterpret_cast<Entry>(dlsym(h, "rith_plugin_descriptor"));
#endif
  // The library stays loaded for the life of the process: the registry holds its functions.
  if (!entry) throw std::runtime_error("'" + path + "' is not a rith plugin (no rith_plugin_descriptor; use RITH_PLUGIN)");
  const Descriptor* d = entry();
  if (!d) throw std::runtime_error("'" + path + "': rith_plugin_descriptor returned nothing");
  return register_plugin(*d, full);
}

void load_from_environment() {
  auto& s = store();
  if (s.env_loaded) return;
  s.env_loaded = true;
  const char* v = std::getenv("RITH_PLUGINS");
  if (!v) return;
#if defined(_WIN32)
  const char sep = ';';
#else
  const char sep = ':';
#endif
  std::string cur;
  for (const char* p = v;; ++p) {
    if (*p == sep || !*p) {
      if (!cur.empty()) {
        try {
          load(cur);
        } catch (const std::exception& e) {
          throw std::runtime_error(std::string("RITH_PLUGINS: ") + e.what());
        }
      }
      cur.clear();
      if (!*p) break;
    } else {
      cur += *p;
    }
  }
}

// ---- checks and glue ----
std::vector<char> tpi_candidates(const Netlist& nl, const std::vector<char>& allowed) {
  std::vector<char> c(nl.size(), 1);
  for (GateId g = 0; g < nl.size(); ++g) {
    const GateType t = nl.gate(g).type;
    if (t == GateType::Input || t == GateType::Const0 || t == GateType::Const1 || t == GateType::Undefined) c[g] = 0;
    if (!allowed.empty() && (g >= allowed.size() || !allowed[g])) c[g] = 0;
  }
  for (const GateId f : nl.flops())
    if (nl.gate(f).clock != kNoGate) c[nl.gate(f).clock] = 0;
  return c;
}

void check_test_points(const TpiRequest& req, const std::vector<TestPoint>& points, const std::string& method) {
  const Netlist& nl = *req.netlist;
  if (points.size() > req.max_points)
    throw std::runtime_error("tpi method " + method + " returned " + std::to_string(points.size()) +
                             " points, more than the " + std::to_string(req.max_points) + " allowed");
  std::set<std::pair<GateId, int>> seen;
  std::set<GateId> controlled;
  for (const auto& p : points) {
    const std::string what = "tpi method " + method + ": ";
    if (p.net >= nl.size()) throw std::runtime_error(what + "point on gate id " + std::to_string(p.net) + ", which does not exist");
    const std::string pt = std::string(to_string(p.kind)) + " point on " + nl.gate(p.net).name;
    if (!req.may_use(p.net))
      throw std::runtime_error(what + pt + ": not a net a test point can go on (input, constant, clock, or inside a cell)");
    if (p.kind == TpKind::Observe && !req.observe) throw std::runtime_error(what + pt + ": observe points are turned off");
    if (p.kind != TpKind::Observe && !req.control) throw std::runtime_error(what + pt + ": control points are turned off");
    if (!seen.emplace(p.net, static_cast<int>(p.kind)).second) throw std::runtime_error(what + pt + " is given twice");
    if (p.kind != TpKind::Observe && !controlled.insert(p.net).second)
      throw std::runtime_error(what + "two control points on " + nl.gate(p.net).name);
  }
}

std::vector<std::string> unknown_params(const Params& p, const std::vector<const std::vector<Param>*>& declared) {
  std::vector<std::string> bad;
  for (const auto& [k, v] : p.values()) {
    bool ok = false;
    for (const auto* d : declared)
      for (const auto& x : *d) ok = ok || x.name == k;
    if (!ok) bad.push_back(k);
  }
  return bad;
}

void apply_to_atpg(AtpgConfig& cfg, const AtpgHeuristic* h, const FaultListMethod* f, const Context& ctx) {
  if (f) {
    cfg.pins = nullptr;
    cfg.fault_list = [f, ctx](const Netlist& nl) {
      Context c = ctx;
      FaultList fl = f->build(nl, c);
      if (fl.weight.empty()) fl.weight.assign(fl.faults.size(), 1);
      if (fl.weight.size() != fl.faults.size())
        throw std::runtime_error("fault list " + f->name + ": " + std::to_string(fl.weight.size()) + " weights for " +
                                 std::to_string(fl.faults.size()) + " faults");
      std::size_t total = 0;
      for (std::size_t i = 0; i < fl.faults.size(); ++i) {
        const Fault& x = fl.faults[i];
        if (x.gate >= nl.size()) throw std::runtime_error("fault list " + f->name + ": a fault on a gate that does not exist");
        if (x.pin != Fault::kOutputPin && (x.pin < 0 || static_cast<std::size_t>(x.pin) >= nl.fanins(x.gate).size()))
          throw std::runtime_error("fault list " + f->name + ": pin " + std::to_string(x.pin) + " of " +
                                   nl.gate(x.gate).name + " does not exist");
        total += fl.weight[i];
      }
      fl.uncollapsed = total;
      return fl;
    };
  }
  if (h && h->order_faults)
    cfg.fault_order = [h, ctx](const Netlist& nl, const FaultList& fl, const std::vector<char>& det) {
      Context c = ctx;
      return h->order_faults(nl, fl, det, c);
    };
  if (h && h->seed_patterns)
    cfg.seed_patterns = [h, ctx](const Netlist& nl, const FaultList& fl) {
      Context c = ctx;
      return h->seed_patterns(nl, fl, c);
    };
}

// ---- rith's own methods ----
namespace {

void add_builtins(Store& s) {
  // The COP-greedy TPI, also reachable through the registry (bindings, `plugins`).
  TpiMethod g;
  g.name = default_tpi_method();
  g.summary = "greedy on COP, re-aimed by fault simulation (rith's baseline)";
  g.details = "Each round shortlists candidates by cheap COP scores, re-scores them exactly and keeps the best; "
              "every few points a fault simulation re-aims the cost at the faults that really escape.";
  g.params = {{"refine-every", "N", "fault-simulate every N points; 0 = pure COP (same as --cop-only)", "4"},
              {"shortlist", "N", "candidates re-scored exactly per round", "64"}};
  g.select = [](const TpiRequest& req, Context& ctx) {
    TpiConfig cfg;
    cfg.max_points = req.max_points;
    cfg.patterns = req.patterns;
    cfg.observe = req.observe;
    cfg.control = req.control;
    cfg.allowed = req.candidates;
    cfg.seed = ctx.seed;
    cfg.threads = ctx.threads;
    cfg.refine_every = static_cast<std::size_t>(std::max(0LL, ctx.params.integer("refine-every", 4)));
    cfg.shortlist = static_cast<std::size_t>(std::max(1LL, ctx.params.integer("shortlist", 64)));
    return select_test_points(*req.netlist, cfg).points;
  };
  s.tpi.push_back(std::move(g));
  s.owner["tpi method " + std::string(default_tpi_method())] = "built-in";
}

}  // namespace

}  // namespace rith::plugin

// ---- commands ----
namespace rith::cli::detail {

namespace {

std::string param_line(const plugin::Param& p) {
  std::string l = p.name + (p.value.empty() ? "" : "=" + p.value);
  if (l.size() < 22) l += std::string(22 - l.size(), ' ');
  else l += "  ";
  l += p.help;
  if (!p.def.empty()) l += " (default " + p.def + ")";
  return l;
}

template <class M>
Json method_json(const M& m, const std::string& kind) {
  Json j;
  j["name"] = m.name;
  j["from"] = plugin::owner_of(kind + " " + m.name);
  j["summary"] = m.summary;
  if (!m.details.empty()) j["details"] = m.details;
  Json& ps = j["params"] = Json::array();
  for (const auto& p : m.params) {
    Json x;
    x["name"] = p.name;
    x["help"] = p.help;
    if (!p.def.empty()) x["default"] = p.def;
    ps.push_back(std::move(x));
  }
  return j;
}

template <class M>
void print_methods(Session& s, const std::vector<M>& v, const std::string& kind, const char* title, Json& out) {
  if (*title) s.print("\n%s\n", title);
  Json& arr = out = Json::array();
  if (v.empty()) s.print("  (none)\n");
  for (const auto& m : v) {
    const std::string from = plugin::owner_of(kind + " " + m.name);
    s.print("  %-18s %s [%s]\n", m.name.c_str(), m.summary.c_str(), from.c_str());
    for (const auto& p : m.params) s.print("      -param %s\n", param_line(p).c_str());
    arr.push_back(method_json(m, kind));
  }
}

void print_loaded(Session& s, const plugin::PluginInfo& p) {
  s.print("loaded        %s %s%s\n", p.name.c_str(), p.version.c_str(),
          p.file.empty() ? "" : (" from " + p.file).c_str());
  for (const auto& x : p.provides) s.print("  provides    %s\n", x.c_str());
}

Json info_json(const plugin::PluginInfo& p) {
  Json j;
  j["name"] = p.name;
  j["version"] = p.version;
  j["description"] = p.description;
  j["file"] = p.file;
  Json& pr = j["provides"] = Json::array();
  for (const auto& x : p.provides) pr.push_back(x);
  return j;
}

int cmd_plugin(Session& s, const Args& a) {
  const auto& p = plugin::load(a.pos[0]);
  print_loaded(s, p);
  s.result() = info_json(p);
  return 0;
}

int cmd_plugins(Session& s, const Args&) {
  Json& r = s.result();
  Json& pl = r["plugins"] = Json::array();
  s.print("plugins loaded\n");
  if (plugin::plugins().empty()) s.print("  (none: load one with 'rith --plugin FILE', 'plugin FILE' or RITH_PLUGINS)\n");
  for (const auto& p : plugin::plugins()) {
    s.print("  %-18s %-8s %s\n", p.name.c_str(), p.version.c_str(), p.description.c_str());
    if (!p.file.empty()) s.print("      %s\n", p.file.c_str());
    pl.push_back(info_json(p));
  }
  print_methods(s, plugin::tpi_methods(), "tpi method", "tpi methods (tpi -method NAME, run --tpi-method NAME)",
                r["tpi_methods"]);
  print_methods(s, plugin::atpg_heuristics(), "atpg heuristic", "atpg heuristics (atpg -heuristic NAME)",
                r["atpg_heuristics"]);
  s.print("\nfault lists (atpg -faults NAME)\n");
  s.print("  %-18s %s [built-in]\n", "nets", "every net (stems and fanout branches), collapsed");
  s.print("  %-18s %s [built-in]\n", "pins", "cell pins and ports, as TetraMAX and Tessent count them");
  Json fl;
  print_methods(s, plugin::fault_list_methods(), "fault list", "", fl);
  r["fault_lists"] = fl;
  return 0;
}

}  // namespace

plugin::Params plugin_params(const Args& a) {
  std::map<std::string, std::string> m;
  for (const auto& v : a.all("--param")) {
    const auto eq = v.find('=');
    const std::string k = v.substr(0, eq);
    if (k.empty()) throw UsageError("-param expects NAME=VALUE, got '" + v + "'");
    m[k] = eq == std::string::npos ? "" : v.substr(eq + 1);
  }
  return plugin::Params(std::move(m));
}

void check_params(const plugin::Params& p, const std::vector<std::pair<std::string, const std::vector<plugin::Param>*>>& methods) {
  std::vector<const std::vector<plugin::Param>*> decl;
  std::string names, known;
  for (const auto& [n, d] : methods) {
    decl.push_back(d);
    names += (names.empty() ? "" : " and ") + n;
    for (const auto& x : *d) known += (known.empty() ? "" : ", ") + x.name;
  }
  const auto bad = plugin::unknown_params(p, decl);
  if (bad.empty()) return;
  std::vector<std::string> all;
  for (const auto* d : decl)
    for (const auto& x : *d) all.push_back(x.name);
  const auto near = suggest(bad[0], all);
  throw UsageError("unknown -param '" + bad[0] + "' for " + (names.empty() ? "this command" : names) +
                   (known.empty() ? " (it takes none)" : " (it takes: " + known + ")") +
                   (near.empty() ? "" : "; did you mean " + near + "?"));
}

plugin::Context plugin_context(Session& s, std::uint64_t seed, plugin::Params p, Json& report) {
  plugin::Context c;
  c.params = std::move(p);
  c.seed = seed;
  c.log = [&s](const std::string& line) { s.print("%s\n", line.c_str()); };
  c.report = &report;
  return c;
}

// ---- choosing methods on a command line ----
bool TpiChoice::builtin() const {
  return method && method->name == plugin::default_tpi_method() &&
         plugin::owner_of("tpi method " + method->name) == "built-in";
}

namespace {
template <class M>
std::string names_of(const std::vector<M>& v, std::vector<std::string>* out = nullptr) {
  std::string all;
  for (const auto& m : v) {
    all += (all.empty() ? "" : ", ") + m.name;
    if (out) out->push_back(m.name);
  }
  return all;
}
}  // namespace

TpiChoice tpi_choice(const Args& a, bool check_now) {
  TpiChoice c;
  const std::string name = a.text("--method", a.text("--tpi-method", plugin::default_tpi_method()));
  c.method = plugin::find_tpi_method(name);
  if (!c.method) {
    std::vector<std::string> v;
    const std::string all = names_of(plugin::tpi_methods(), &v);
    const auto near = suggest(name, v);
    throw UsageError("unknown tpi method '" + name + "' (methods: " + all + ")" +
                     (near.empty() ? "" : "; did you mean " + near + "?") +
                     "; a plugin's methods need the plugin loaded first (--plugin FILE)");
  }
  c.params = plugin_params(a);
  if (check_now) check_params(c.params, {{"tpi method " + c.method->name, &c.method->params}});
  return c;
}

void atpg_plugin_options(const Args& a, AtpgRequest& req, bool check_now) {
  req.params = plugin_params(a);
  std::vector<std::pair<std::string, const std::vector<plugin::Param>*>> used;
  if (const auto h = a.text("--heuristic"); !h.empty() && h != "default") {
    req.heuristic = plugin::find_atpg_heuristic(h);
    if (!req.heuristic) {
      std::vector<std::string> v;
      const std::string all = names_of(plugin::atpg_heuristics(), &v);
      const auto near = suggest(h, v);
      throw UsageError("unknown atpg heuristic '" + h + "' (" + (all.empty() ? "none loaded" : "heuristics: " + all) +
                       ")" + (near.empty() ? "" : "; did you mean " + near + "?") +
                       "; a plugin's heuristics need the plugin loaded first (--plugin FILE)");
    }
    used.emplace_back("atpg heuristic " + h, &req.heuristic->params);
  }
  const std::string f = a.text("--faults", "nets");
  if (f != "nets" && f != "pins") {
    req.fault_list = plugin::find_fault_list_method(f);
    if (!req.fault_list) {
      std::vector<std::string> v = {"nets", "pins"};
      const std::string all = names_of(plugin::fault_list_methods(), &v);
      const auto near = suggest(f, v);
      throw UsageError("--faults must be nets, pins or a plugin's fault list, not '" + f + "'" +
                       (all.empty() ? "" : " (loaded: " + all + ")") + (near.empty() ? "" : "; did you mean " + near + "?"));
    }
    used.emplace_back("fault list " + f, &req.fault_list->params);
  }
  if (check_now) check_params(req.params, used);
}

std::string atpg_method_label(const AtpgRequest& req) {
  std::string l;
  if (req.heuristic) l += "heuristic " + req.heuristic->name;
  if (req.fault_list) l += (l.empty() ? "" : ", ") + std::string("faults ") + req.fault_list->name;
  return l;
}

std::vector<OptionSpec> tpi_method_options(const std::string& method_option) {
  return {{method_option, "NAME", "how points are chosen: greedy, or a plugin's method (see 'rith plugins')",
           plugin::default_tpi_method(), false, {}},
          {"--param", "NAME=VALUE", "a parameter of the chosen method(s); repeatable", "", true, {}}};
}

void add_plugin_commands() {
  register_command({"plugin", "<file>", "load a plugin (.so/.dylib/.dll) for the rest of the session",
                    "A plugin adds TPI methods, ATPG heuristics, fault lists or whole commands; 'plugins' lists them. "
                    "Plugins can also be loaded with 'rith --plugin FILE ...' or the RITH_PLUGINS environment "
                    "variable (files separated by ':', ';' on Windows). See docs/plugins.md.",
                    "plugins", 1, 1, {}, {"plugin build/plugins/librith_example_plugin.so"}, cmd_plugin});
  register_command({"plugins", "", "list loaded plugins and every TPI method, ATPG heuristic and fault list",
                    "", "plugins", 0, 0, {}, {"rith --plugin ./mytpi.so plugins"}, cmd_plugins});
}

}  // namespace rith::cli::detail
