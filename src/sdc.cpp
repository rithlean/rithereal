// SPDX-License-Identifier: Apache-2.0
// SDC reader: a small Tcl subset and the commands DFT needs (see sdc.hpp).
#include "rith/sdc.hpp"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <optional>
#include <set>
#include <sstream>
#include <stdexcept>

namespace rith {

namespace {

// Commands that only matter to timing; skipped without a warning.
const std::set<std::string>& timing_commands() {
  static const std::set<std::string> s = {
      "set_input_delay", "set_output_delay", "set_load", "set_driving_cell", "set_drive", "set_input_transition",
      "set_max_transition", "set_min_transition", "set_max_capacitance", "set_min_capacitance", "set_max_fanout",
      "set_fanout_load", "set_port_fanout_number", "set_max_area", "set_clock_uncertainty", "set_clock_latency",
      "set_clock_transition", "set_clock_groups", "set_clock_sense", "set_sense", "set_propagated_clock",
      "set_clock_gating_check", "set_false_path", "set_multicycle_path", "set_max_delay", "set_min_delay",
      "set_disable_timing", "set_data_check", "set_max_time_borrow", "group_path", "set_wire_load_model",
      "set_wire_load_mode", "set_wire_load_selection_group", "set_wire_load_min_block_size", "set_operating_conditions",
      "set_ideal_network", "set_ideal_latency", "set_ideal_transition", "set_dont_touch_network", "set_dont_touch",
      "set_resistance", "set_timing_derate", "set_max_dynamic_power", "set_max_leakage_power", "set_max_total_power",
      "set_voltage", "set_level_shifter_strategy", "set_level_shifter_threshold", "set_min_porosity",
      "set_input_parasitics", "set_annotated_delay", "set_annotated_check", "set_load_unit", "set_clock_exclusivity",
      "set_case_analysis_propagation", "set_min_pulse_width", "set_max_skew", "set_min_delay_path",
      "set_hierarchy_separator", "set_max_net_length", "set_critical_range", "set_cost_priority",
      "set_fix_hold", "set_fix_multiple_port_nets", "set_auto_disable_drc_nets", "set_aocvm_coefficient",
      "set_switching_activity", "set_power_budget", "set_ocv_sigma", "set_path_margin", "set_rtl_load",
      "create_voltage_area", "set_port_attributes", "set_size_only", "set_clock_latency_derate"};
  return s;
}

struct Obj {
  enum Kind { Port, Pin, Net, Cell, Clock, Design };
  Kind kind = Port;
  std::string name;  // a name pattern
};

struct Val {
  std::string text;
  bool objects = false;
  std::vector<Obj> objs;
};

std::string trim(const std::string& s) {
  std::size_t a = 0, b = s.size();
  while (a < b && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
  while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
  return s.substr(a, b - a);
}

// Splits a Tcl list: words separated by white space, {} and "" group.
std::vector<std::string> split_list(const std::string& s) {
  std::vector<std::string> v;
  std::size_t i = 0;
  while (i < s.size()) {
    while (i < s.size() && std::isspace(static_cast<unsigned char>(s[i]))) ++i;
    if (i >= s.size()) break;
    std::string w;
    if (s[i] == '{') {
      int depth = 1;
      ++i;
      while (i < s.size() && depth) {
        if (s[i] == '\\' && i + 1 < s.size()) {
          w += s[i++];
        } else if (s[i] == '{') {
          ++depth;
        } else if (s[i] == '}' && --depth == 0) {
          ++i;
          break;
        }
        w += s[i++];
      }
    } else if (s[i] == '"') {
      ++i;
      while (i < s.size() && s[i] != '"') {
        if (s[i] == '\\' && i + 1 < s.size()) ++i;
        w += s[i++];
      }
      ++i;
    } else {
      while (i < s.size() && !std::isspace(static_cast<unsigned char>(s[i]))) {
        if (s[i] == '\\' && i + 1 < s.size()) ++i;
        w += s[i++];
      }
    }
    v.push_back(w);
  }
  return v;
}

std::vector<std::string> names_of(const Val& v) {
  if (!v.objects) return split_list(v.text);
  std::vector<std::string> r;
  for (const auto& o : v.objs) r.push_back(o.name);
  return r;
}

std::string as_text(const Val& v) {
  if (!v.objects) return v.text;
  std::string r;
  for (const auto& o : v.objs) r += (r.empty() ? "" : " ") + o.name;
  return r;
}

// "[0]", "[*]", "[3:0]" after a name: a bus index, not a command (DC accepts
// `get_ports data[0]` without braces).
bool looks_like_index(const std::string& inner) {
  if (inner.empty()) return false;
  for (const char c : inner)
    if (!std::isdigit(static_cast<unsigned char>(c)) && c != '*' && c != ':' && c != '?') return false;
  return true;
}

double to_number(const std::string& s, const std::string& what) {
  try {
    std::size_t used = 0;
    const double d = std::stod(s, &used);
    if (trim(s.substr(used)).empty()) return d;
  } catch (const std::exception&) {
  }
  throw std::runtime_error(what + " expects a number, got '" + s + "'");
}

class Reader {
 public:
  Reader(const std::string& src, const std::string& file, int line, Sdc& out, std::map<std::string, std::string>& vars)
      : src_(src), file_(file), line_(line), out_(out), vars_(vars) {}

  // Runs every command; the value of the last one (for [substitution]).
  Val run() {
    Val last;
    std::vector<Val> words;
    while (next_command(words)) {
      if (!words.empty()) last = eval(words);
    }
    return last;
  }

 private:
  [[noreturn]] void fail(const std::string& msg) const { fail_at(line_, msg); }
  [[noreturn]] void fail_at(int line, const std::string& msg) const {
    throw std::runtime_error(file_ + ":" + std::to_string(line) + ": " + msg);
  }
  std::string where() const { return file_ + ":" + std::to_string(cmd_line_) + ": "; }
  void warn(const std::string& msg) { out_.warnings.push_back(where() + msg); }

  bool at_end() const { return i_ >= src_.size(); }
  char peek() const { return src_[i_]; }
  void advance() {
    if (src_[i_] == '\n') ++line_;
    ++i_;
  }
  bool continuation() const { return i_ + 1 < src_.size() && src_[i_] == '\\' && src_[i_ + 1] == '\n'; }
  void skip_blanks() {
    while (!at_end()) {
      if (peek() == ' ' || peek() == '\t' || peek() == '\r') advance();
      else if (continuation()) advance(), advance();
      else break;
    }
  }

  // Reads one command's words; false at the end of the script.
  bool next_command(std::vector<Val>& words) {
    words.clear();
    // Between commands: blank lines, ';' and comments.
    while (!at_end()) {
      skip_blanks();
      if (at_end()) break;
      if (peek() == '\n' || peek() == ';') {
        advance();
      } else if (peek() == '#') {
        while (!at_end() && peek() != '\n') {
          if (continuation()) advance();
          advance();
        }
      } else {
        break;
      }
    }
    if (at_end()) return false;
    cmd_line_ = line_;
    while (true) {
      skip_blanks();
      if (at_end() || peek() == '\n' || peek() == ';') break;
      words.push_back(word());
    }
    return true;
  }

  // The text between [ and its ], with the line it starts on.
  std::string bracketed() {
    const int start = line_;
    advance();  // [
    std::string s;
    int depth = 1, braces = 0;
    while (true) {
      if (at_end()) fail_at(start, "missing ']'");
      const char c = peek();
      if (c == '\\' && i_ + 1 < src_.size()) {
        s += c;
        advance();
      } else if (c == '{') {
        ++braces;
      } else if (c == '}') {
        if (braces) --braces;
      } else if (c == '[' && !braces) {
        ++depth;
      } else if (c == ']' && !braces && --depth == 0) {
        advance();
        return s;
      }
      s += peek();
      advance();
    }
  }

  // One substitution: [cmd ...], or a bus index kept as text.
  Val substitute() {
    const int at = line_;
    const std::string inner = bracketed();
    if (looks_like_index(trim(inner))) return Val{"[" + inner + "]", false, {}};
    Reader sub(inner, file_, at, out_, vars_);
    return sub.run();
  }

  std::string variable() {
    advance();  // $
    std::string name;
    if (!at_end() && peek() == '{') {
      advance();
      while (!at_end() && peek() != '}') name += peek(), advance();
      if (at_end()) fail("missing '}' after ${");
      advance();
    } else {
      while (!at_end() && (std::isalnum(static_cast<unsigned char>(peek())) || peek() == '_' || peek() == ':'))
        name += peek(), advance();
    }
    if (name.empty()) return "$";
    const auto it = vars_.find(name);
    if (it == vars_.end()) fail("no variable '" + name + "'");
    return it->second;
  }

  Val word() {
    const int start = line_;
    if (peek() == '{') {
      advance();
      std::string s;
      int depth = 1;
      while (true) {
        if (at_end()) fail_at(start, "missing '}'");
        if (continuation()) {
          advance(), advance();
          s += ' ';
          continue;
        }
        const char c = peek();
        if (c == '\\' && i_ + 1 < src_.size()) {
          s += c;
          advance();
        } else if (c == '{') {
          ++depth;
        } else if (c == '}' && --depth == 0) {
          advance();
          break;
        }
        s += peek();
        advance();
      }
      return Val{s, false, {}};
    }
    const bool quoted = peek() == '"';
    if (quoted) advance();
    std::vector<Val> parts;
    std::string text;
    auto flush = [&] {
      if (!text.empty()) parts.push_back(Val{text, false, {}});
      text.clear();
    };
    while (true) {
      if (at_end()) {
        if (quoted) fail_at(start, "missing '\"'");
        break;
      }
      const char c = peek();
      if (quoted && c == '"') {
        advance();
        break;
      }
      if (!quoted && (c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == ';')) break;
      if (continuation()) {
        if (!quoted) break;
        advance(), advance();
        text += ' ';
      } else if (c == '\\') {
        advance();
        if (at_end()) break;
        text += peek();
        advance();
      } else if (c == '[') {
        flush();
        parts.push_back(substitute());
      } else if (c == '$') {
        text += variable();
      } else {
        text += c;
        advance();
      }
    }
    flush();
    if (parts.size() == 1) return parts[0];
    Val v;
    for (const auto& p : parts) v.text += as_text(p);
    return v;
  }

  // ---- commands ----
  Val objects(const std::vector<Val>& w, Obj::Kind kind) {
    Val r;
    r.objects = true;
    for (std::size_t k = 1; k < w.size(); ++k) {
      const std::string& t = w[k].objects ? std::string() : w[k].text;
      if (!t.empty() && t[0] == '-') {
        if (t == "-filter" || t == "-of_objects" || t == "-of") {
          warn(w[0].text + " " + t + " is not supported; the option is ignored");
          ++k;
        } else if (t == "-regexp") {
          warn(w[0].text + " -regexp is not supported; the patterns are read as wildcards");
        }
        continue;  // -quiet, -nocase, -exact, -hierarchical
      }
      for (const auto& n : names_of(w[k])) r.objs.push_back({kind, n});
    }
    return r;
  }

  // The objects a command acts on, as ports or pins.
  void targets(const Val& v, std::vector<std::pair<std::string, bool>>& out) {
    if (!v.objects) {
      for (const auto& n : split_list(v.text)) out.emplace_back(n, false);  // a bare name: a port
      return;
    }
    for (const auto& o : v.objs) {
      if (o.kind == Obj::Clock || o.kind == Obj::Design) continue;
      out.emplace_back(o.name, o.kind != Obj::Port);
    }
  }

  void create_clock(const std::vector<Val>& w) {
    SdcClock c;
    c.file = file_;
    c.line = cmd_line_;
    bool has_period = false;
    std::vector<std::pair<std::string, bool>> src;
    for (std::size_t k = 1; k < w.size(); ++k) {
      const std::string t = w[k].objects ? std::string() : w[k].text;
      auto value = [&]() -> std::string {
        if (k + 1 >= w.size()) {
          warn("create_clock " + t + " needs a value");
          return "";
        }
        return as_text(w[++k]);
      };
      if (t == "-name") c.name = value();
      else if (t == "-period") c.period = to_number(value(), "create_clock -period"), has_period = true;
      else if (t == "-waveform") {
        for (const auto& e : split_list(value())) c.waveform.push_back(to_number(e, "create_clock -waveform"));
      } else if (t == "-comment") value();
      else if (t == "-add") continue;
      else if (!t.empty() && t[0] == '-') warn("create_clock " + t + " is not supported; ignored");
      else targets(w[k], src);
    }
    for (const auto& [n, pin] : src) {
      c.sources.push_back(n);
      c.on_pins = c.on_pins || pin;
    }
    if (c.name.empty() && !c.sources.empty()) c.name = c.sources[0];
    if (c.name.empty()) {
      warn("create_clock with neither -name nor a source; ignored");
      return;
    }
    if (!has_period) warn("create_clock " + c.name + " has no -period");
    out_.clocks.push_back(std::move(c));
  }

  void case_analysis(const std::vector<Val>& w, std::size_t first, std::optional<bool> fixed) {
    std::optional<bool> value = fixed;
    std::vector<std::pair<std::string, bool>> objs;
    for (std::size_t k = first; k < w.size(); ++k) {
      if (!fixed && k == first) {
        std::string t = as_text(w[k]);
        std::transform(t.begin(), t.end(), t.begin(), [](unsigned char c) { return std::tolower(c); });
        if (t == "0" || t == "zero" || t == "1'b0") value = false;
        else if (t == "1" || t == "one" || t == "1'b1") value = true;
        else if (t == "rise" || t == "rising" || t == "fall" || t == "falling") {
          warn("set_case_analysis " + t + " (a transition) is not used by ATPG; ignored");
          return;
        } else {
          warn("set_case_analysis: '" + t + "' is not 0, 1, zero or one; ignored");
          return;
        }
        continue;
      }
      targets(w[k], objs);
    }
    if (!value) {
      warn(w[0].text + " without a value; ignored");
      return;
    }
    if (objs.empty()) warn(w[0].text + " without objects; ignored");
    for (const auto& [n, pin] : objs) out_.cases.push_back({n, pin, *value, file_, cmd_line_});
  }

  Val eval(const std::vector<Val>& w) {
    std::string cmd = as_text(w[0]);
    if (cmd.rfind("::", 0) == 0) cmd = cmd.substr(2);
    if (cmd == "set") {
      if (w.size() == 3) return Val{vars_[as_text(w[1])] = as_text(w[2]), false, {}};
      if (w.size() == 2) {
        const auto it = vars_.find(as_text(w[1]));
        if (it == vars_.end()) fail("no variable '" + as_text(w[1]) + "'");
        return Val{it->second, false, {}};
      }
      fail("usage: set NAME ?VALUE?");
    }
    if (cmd == "get_ports" || cmd == "get_port") return objects(w, Obj::Port);
    if (cmd == "get_pins" || cmd == "get_pin") return objects(w, Obj::Pin);
    if (cmd == "get_nets" || cmd == "get_net") return objects(w, Obj::Net);
    if (cmd == "get_cells" || cmd == "get_cell" || cmd == "all_registers") return objects(w, Obj::Cell);
    if (cmd == "get_clocks" || cmd == "get_clock") return objects(w, Obj::Clock);
    if (cmd == "get_designs" || cmd == "get_design") return objects(w, Obj::Design);
    if (cmd == "all_inputs") return Val{"", true, {{Obj::Port, "*"}}};
    if (cmd == "all_outputs") return Val{"", true, {}};  // nothing rith uses lives on outputs
    if (cmd == "all_clocks") return Val{"", true, {{Obj::Clock, "*"}}};
    if (cmd == "list") {
      Val v;
      for (std::size_t k = 1; k < w.size(); ++k) v.text += (k > 1 ? " " : "") + as_text(w[k]);
      return v;
    }
    if (cmd == "current_design") return w.size() > 1 ? Val{as_text(w[1]), false, {}} : Val{};
    if (cmd == "current_instance") {
      const std::string inst = w.size() > 1 ? as_text(w[1]) : "";
      if (!inst.empty() && inst != "." && inst != "/")
        warn("current_instance " + inst + ": rith reads constraints on the top-level ports only");
      return {};
    }
    if (cmd == "set_units") {
      for (std::size_t k = 1; k + 1 < w.size(); ++k)
        if (as_text(w[k]) == "-time") out_.time_unit = as_text(w[k + 1]);
      return {};
    }
    if (cmd == "create_clock") {
      create_clock(w);
      return {};
    }
    if (cmd == "set_case_analysis") {
      case_analysis(w, 1, std::nullopt);
      return {};
    }
    if (cmd == "set_logic_zero" || cmd == "set_logic_one") {
      case_analysis(w, 1, cmd == "set_logic_one");
      return {};
    }
    if (cmd == "puts" || cmd == "echo" || cmd == "sdc_version") return {};
    if (timing_commands().count(cmd)) ++out_.timing_only[cmd];
    else ++out_.unknown[cmd];
    return {};
  }

  const std::string& src_;
  std::string file_;
  std::size_t i_ = 0;
  int line_ = 1;
  int cmd_line_ = 1;
  Sdc& out_;
  std::map<std::string, std::string>& vars_;
};

bool glob(const char* p, const char* s) {
  // Iterative wildcard match with backtracking on the last '*'.
  const char *star = nullptr, *ss = nullptr;
  while (*s) {
    if (*p == '?' || *p == *s) {
      ++p, ++s;
    } else if (*p == '*') {
      star = p++;
      ss = s;
    } else if (star) {
      p = star + 1;
      s = ++ss;
    } else {
      return false;
    }
  }
  while (*p == '*') ++p;
  return !*p;
}

// The input a flop's clock comes from, through buffers and inverters.
GateId clock_source(const Netlist& nl, GateId ff) {
  GateId c = nl.gate(ff).clock;
  while (c != kNoGate && (nl.gate(c).type == GateType::Buf || nl.gate(c).type == GateType::Not))
    c = nl.fanins(c)[0];
  return c != kNoGate && nl.gate(c).type == GateType::Input ? c : kNoGate;
}

}  // namespace

Sdc read_sdc(std::istream& in, const std::string& filename) {
  std::ostringstream ss;
  ss << in.rdbuf();
  const std::string src = ss.str();
  Sdc sdc;
  sdc.files.push_back(filename);
  std::map<std::string, std::string> vars;
  Reader r(src, filename, 1, sdc, vars);
  r.run();
  const std::size_t unknown = sdc.unknown.size();
  if (unknown) {
    std::string list;
    for (const auto& [c, n] : sdc.unknown) list += (list.empty() ? "" : ", ") + c + (n > 1 ? " x" + std::to_string(n) : "");
    sdc.warnings.push_back(filename + ": skipped command(s) rith does not know: " + list);
  }
  return sdc;
}

Sdc read_sdc_file(const std::string& path) {
  std::ifstream f(path);
  if (!f) throw std::runtime_error("cannot open SDC file '" + path + "'");
  return read_sdc(f, path);
}

void merge_into(Sdc& into, const Sdc& from) {
  into.files.insert(into.files.end(), from.files.begin(), from.files.end());
  into.clocks.insert(into.clocks.end(), from.clocks.begin(), from.clocks.end());
  into.cases.insert(into.cases.end(), from.cases.begin(), from.cases.end());
  for (const auto& [c, n] : from.timing_only) into.timing_only[c] += n;
  for (const auto& [c, n] : from.unknown) into.unknown[c] += n;
  into.warnings.insert(into.warnings.end(), from.warnings.begin(), from.warnings.end());
  if (!from.time_unit.empty()) into.time_unit = from.time_unit;
}

bool sdc_match(const std::string& pattern, const std::string& name) {
  if (glob(pattern.c_str(), name.c_str())) return true;
  // A bus name without an index names every bit.
  const auto br = name.find('[');
  return br != std::string::npos && pattern.find('[') == std::string::npos &&
         glob(pattern.c_str(), name.substr(0, br).c_str());
}

SdcBinding bind_sdc(const Sdc& sdc, const Netlist& nl) {
  SdcBinding b;
  std::vector<std::string> inputs;
  for (const GateId g : nl.inputs()) inputs.push_back(nl.gate(g).name);
  auto matching = [&](const std::string& pattern) {
    std::vector<std::string> r;
    for (const auto& n : inputs)
      if (sdc_match(pattern, n)) r.push_back(n);
    return r;
  };
  auto at = [](const std::string& file, int line) { return file + ":" + std::to_string(line) + ": "; };

  for (const auto& c : sdc.clocks) {
    if (c.sources.empty()) continue;  // a virtual clock, for I/O delays
    if (c.on_pins) {
      b.warnings.push_back(at(c.file, c.line) + "create_clock " + c.name +
                           " is on a pin or net; rith traces clocks to input ports, so it is not used");
      continue;
    }
    for (const auto& p : c.sources) {
      const auto m = matching(p);
      if (m.empty())
        b.warnings.push_back(at(c.file, c.line) + "create_clock " + c.name + ": " + nl.name + " has no input '" + p + "'");
      for (const auto& n : m) b.clocks[n] = c.name;
    }
  }

  std::set<std::string> flop_clocks;
  for (const GateId f : nl.flops())
    if (const GateId c = clock_source(nl, f); c != kNoGate) flop_clocks.insert(nl.gate(c).name);

  std::map<std::string, std::pair<bool, std::string>> set_by;  // input -> value, where
  for (const auto& cs : sdc.cases) {
    const std::string here = at(cs.file, cs.line);
    if (cs.pin) {
      b.warnings.push_back(here + "set_case_analysis on pin or net '" + cs.object +
                           "' is not used (rith holds input ports only)");
      continue;
    }
    const auto m = matching(cs.object);
    if (m.empty()) {
      b.warnings.push_back(here + "set_case_analysis: " + nl.name + " has no input '" + cs.object + "'");
      continue;
    }
    for (const auto& n : m) {
      if (const auto it = b.clocks.find(n); it != b.clocks.end() || flop_clocks.count(n)) {
        b.warnings.push_back(here + "set_case_analysis on '" + n + "' is not used: it is a clock" +
                             (it != b.clocks.end() ? " (create_clock " + it->second + ")" : "") +
                             ", and clocks pulse in capture");
        continue;
      }
      if (const auto it = set_by.find(n); it != set_by.end() && it->second.first != cs.value)
        b.warnings.push_back(here + "set_case_analysis " + (cs.value ? "1" : "0") + " on '" + n +
                             "' replaces the " + (it->second.first ? "1" : "0") + " set at " + it->second.second);
      set_by[n] = {cs.value, here.substr(0, here.size() - 2)};
      b.hold[n] = cs.value;
    }
  }
  return b;
}

std::vector<std::string> check_sdc_clocks(const SdcBinding& b, const Netlist& nl) {
  std::vector<std::string> w;
  std::map<std::string, std::pair<std::size_t, GateId>> used;  // input -> flops, an example
  for (const GateId f : nl.flops())
    if (const GateId c = clock_source(nl, f); c != kNoGate) {
      auto& u = used[nl.gate(c).name];
      if (!u.first++) u.second = f;
    }
  for (const auto& [in, u] : used)
    if (!b.clocks.count(in))
      w.push_back(std::to_string(u.first) + " flop(s), such as " + nl.gate(u.second).name + ", are clocked by '" + in +
                  "', which no create_clock in the SDC declares");
  for (const auto& [in, name] : b.clocks)
    if (!used.count(in))
      w.push_back("SDC clock " + name + " ('" + in + "') clocks no flop directly (it may go through clock gating)");
  return w;
}

}  // namespace rith
