// SPDX-License-Identifier: Apache-2.0
// Option parsing, help text and the command registry.
#include <algorithm>
#include <sstream>

#include "rith/cli.hpp"

#ifndef RITH_VERSION
#define RITH_VERSION "0.0.0"
#endif

namespace rith::cli {

namespace detail {
void add_builtin_commands();  // commands.cpp
void add_flow_command();      // flow.cpp
void add_workspace_commands();  // workspace.cpp
void add_plugin_commands();     // plugin.cpp
}  // namespace detail

std::string version() { return RITH_VERSION; }

// ---- Args ----
std::string Args::text(const std::string& name, const std::string& fallback) const {
  const auto it = values_.find(name);
  return it == values_.end() || it->second.empty() ? fallback : it->second.back();
}

std::size_t Args::count(const std::string& name, std::size_t fallback) const {
  const auto it = values_.find(name);
  if (it == values_.end() || it->second.empty()) return fallback;
  const std::string& v = it->second.back();
  const bool digits = !v.empty() && std::all_of(v.begin(), v.end(), [](char c) { return c >= '0' && c <= '9'; });
  if (!digits || v.size() > 19) throw UsageError(name + " expects a whole number, got '" + v + "'");
  return static_cast<std::size_t>(std::stoull(v));
}

std::vector<std::string> Args::all(const std::string& name) const {
  const auto it = values_.find(name);
  return it == values_.end() ? std::vector<std::string>{} : it->second;
}

std::map<std::string, bool> Args::ties(const std::string& name) const {
  std::map<std::string, bool> t;
  for (const auto& s : all(name)) {
    const auto eq = s.rfind('=');
    if (eq == std::string::npos || eq == 0 || (s.substr(eq + 1) != "0" && s.substr(eq + 1) != "1"))
      throw UsageError(name + " expects NAME=0 or NAME=1, got '" + s + "'");
    t[s.substr(0, eq)] = s[eq + 1] == '1';
  }
  return t;
}

// ---- parsing ----
const std::vector<OptionSpec>& global_options() {
  static const std::vector<OptionSpec> g = {
      {"--lib", "FILE", "Liberty cell library, needed for mapped Verilog", "", true, {}},
      {"--sdc", "FILE", "SDC constraints: create_clock, and set_case_analysis inputs held like --tie", "", true, {}},
      {"--json", "FILE", "also write a machine-readable report; '-' prints only the JSON", "", false, {}},
      {"--quiet", "", "print only warnings and errors", "", false, {"-q"}},
      {"--help", "", "show this help", "", false, {"-h"}},
  };
  return g;
}

namespace {

const OptionSpec* lookup(const std::vector<const OptionSpec*>& specs, const std::string& name) {
  for (const auto* s : specs) {
    if (s->name == name) return s;
    for (const auto& a : s->aliases)
      if (a == name) return s;
  }
  return nullptr;
}

bool looks_like_option(const std::string& t) {
  if (t.size() < 2 || t[0] != '-') return false;
  return !(t[1] >= '0' && t[1] <= '9');  // "-1" is a value
}

}  // namespace

Args parse_args(const CommandSpec& cmd, const std::vector<std::string>& tokens) {
  std::vector<const OptionSpec*> specs;
  for (const auto& o : cmd.options) specs.push_back(&o);
  for (const auto& o : global_options()) specs.push_back(&o);

  Args a;
  a.raw = tokens;
  bool only_pos = false;
  for (std::size_t i = 0; i < tokens.size(); ++i) {
    const std::string& t = tokens[i];
    if (only_pos || !looks_like_option(t)) {
      a.pos.push_back(t);
      continue;
    }
    if (t == "--") {
      only_pos = true;
      continue;
    }
    std::string name = t, inline_value;
    bool has_inline = false;
    if (const auto eq = t.find('='); t.rfind("--", 0) == 0 && eq != std::string::npos) {
      name = t.substr(0, eq);
      inline_value = t.substr(eq + 1);
      has_inline = true;
    }
    const OptionSpec* s = lookup(specs, name);
    if (!s && name.size() > 2 && name[1] != '-') s = lookup(specs, "-" + name);  // EDA style: -points
    if (!s) {
      std::vector<std::string> names;
      for (const auto* o : specs) names.push_back(o->name);
      const std::string near = suggest(name, names);
      throw UsageError("unknown option '" + name + "' for 'rith " + cmd.name + "'" +
                       (near.empty() ? "" : " (did you mean " + near + "?)"));
    }
    if (s->value.empty()) {
      if (has_inline) throw UsageError(s->name + " takes no value");
      a.set(s->name, "1");
      continue;
    }
    std::string v;
    if (has_inline) {
      v = inline_value;
    } else {
      if (i + 1 >= tokens.size()) throw UsageError(s->name + " needs a value (" + s->value + ")");
      v = tokens[++i];
    }
    // Given twice: the last one wins (a script sets a default, the caller overrides it).
    if (!s->repeat) a.clear(s->name);
    a.set(s->name, std::move(v));
  }
  if (a.has("--help")) return a;
  if (a.pos.size() < cmd.min_args)
    throw UsageError("'rith " + cmd.name + "' needs " + cmd.args + " (see 'rith help " + cmd.name + "')");
  if (a.pos.size() > cmd.max_args)
    throw UsageError("unexpected argument '" + a.pos[cmd.max_args] + "' for 'rith " + cmd.name + "'");
  return a;
}

std::string suggest(const std::string& word, const std::vector<std::string>& candidates) {
  auto dist = [](const std::string& x, const std::string& y) {
    std::vector<std::size_t> prev(y.size() + 1), cur(y.size() + 1);
    for (std::size_t j = 0; j <= y.size(); ++j) prev[j] = j;
    for (std::size_t i = 1; i <= x.size(); ++i) {
      cur[0] = i;
      for (std::size_t j = 1; j <= y.size(); ++j)
        cur[j] = std::min({prev[j] + 1, cur[j - 1] + 1, prev[j - 1] + (x[i - 1] != y[j - 1])});
      std::swap(prev, cur);
    }
    return prev[y.size()];
  };
  std::string best;
  std::size_t best_d = std::max<std::size_t>(2, word.size() / 3) + 1;
  for (const auto& c : candidates) {
    const auto d = dist(word, c);
    if (d < best_d) best_d = d, best = c;
  }
  return best;
}

// ---- help ----
namespace {

void option_lines(std::ostringstream& o, const std::vector<OptionSpec>& opts) {
  for (const auto& s : opts) {
    std::string left = "  " + s.name;
    for (const auto& a : s.aliases) left += ", " + a;
    if (!s.value.empty()) left += " " + s.value;
    if (left.size() < 26) left.resize(26, ' ');
    else left += "  ";
    o << left << s.help;
    if (!s.def.empty()) o << " (default " << s.def << ")";
    if (s.repeat) o << "; repeatable";
    o << "\n";
  }
}

// Wraps lines longer than `width` at spaces; lines that start with a space
// (tables, lists) are left alone.
std::string wrap(const std::string& text, std::size_t width) {
  std::string out, line;
  std::istringstream in(text);
  bool first = true;
  while (std::getline(in, line)) {
    if (!first) out += "\n";
    first = false;
    if (line.size() <= width || line[0] == ' ') {
      out += line;
      continue;
    }
    std::size_t col = 0;
    std::istringstream words(line);
    std::string w;
    while (words >> w) {
      if (col && col + 1 + w.size() > width) {
        out += "\n";
        col = 0;
      } else if (col) {
        out += ' ';
        ++col;
      }
      out += w;
      col += w.size();
    }
  }
  return out;
}

}  // namespace

std::string command_help(const CommandSpec& cmd) {
  std::ostringstream o;
  o << "usage: rith " << cmd.name << (cmd.args.empty() ? "" : " " + cmd.args) << " [options]\n\n";
  o << cmd.summary << "\n";
  if (!cmd.details.empty()) o << "\n" << wrap(cmd.details, 88) << "\n";
  if (!cmd.options.empty()) {
    o << "\noptions:\n";
    option_lines(o, cmd.options);
  }
  o << "\nglobal options (any command, anywhere on the line):\n";
  option_lines(o, global_options());
  if (!cmd.examples.empty()) {
    o << "\nexamples:\n";
    for (const auto& e : cmd.examples) o << "  " << e << "\n";
  }
  return o.str();
}

std::string main_help() {
  std::ostringstream o;
  o << "rith " << version() << " - open-source design-for-test tools\n\n"
    << "usage:\n"
    << "  rith <command> <files> [options]        run one command\n"
    << "  rith -f flow.tcl [--var NAME=VALUE ...]  run a script of commands (Tcl-style syntax)\n"
    << "  rith shell                              interactive shell, same commands as scripts\n"
    << "  rith help <command>                     every option of one command\n"
    << "  rith --version\n";
  const std::vector<std::pair<std::string, std::string>> groups = {
      {"inspect", "look at a netlist"}, {"dft", "DFT steps"}, {"flow", "whole flow"},
      {"session", "loaded design (rith shell and scripts; tpi, scan, atpg without a file use it)"},
      {"plugins", "plugins (research methods loaded at run time)"}};
  for (const auto& [g, title] : groups) {
    bool any = false;
    for (const auto& c : commands()) {
      if (c.group != g) continue;
      if (!any) o << "\n" << title << ":\n";
      any = true;
      std::string left = "  " + c.name + " " + c.args;
      if (left.size() < 34) left.resize(34, ' ');
      else left += "  ";
      o << left << c.summary << "\n";
    }
  }
  bool other = false;
  for (const auto& c : commands())
    if (c.group != "inspect" && c.group != "dft" && c.group != "flow" && c.group != "session" &&
        c.group != "plugins") {
      if (!other) o << "\nother:\n";
      other = true;
      o << "  " << c.name << " " << c.args << "  " << c.summary << "\n";
    }
  o << "\nglobal options (any command, anywhere on the line):\n";
  option_lines(o, global_options());
  o << "\nbefore the command:\n"
    << "  --plugin FILE             load a plugin first (also: RITH_PLUGINS=FILE:FILE); repeatable\n"
    << "\nscript options (with -f):\n"
    << "  --var NAME=VALUE          set a script variable before the script starts; repeatable\n"
    << "  --keep-going              continue after a command fails (exit code is the first failure)\n"
    << "\nFormats are chosen by extension: .bench, .v. Exit codes: 0 ok, 1 failed or a check\n"
    << "failed, 2 bad command line.\n"
    << "\nexamples:\n"
    << "  rith stats circuits/iscas85/c17.bench\n"
    << "  rith atpg s9234.bench --json s9234.json\n"
    << "  rith run design.v --lib cells.lib --chains 4 -o out/\n"
    << "  rith -f flow.tcl --var design=s9234\n";
  return o.str();
}

// ---- registry ----
namespace {
std::vector<CommandSpec>& command_registry() {
  static std::vector<CommandSpec> r;
  static bool init = false;
  if (!init) {
    init = true;
    detail::add_builtin_commands();
    detail::add_flow_command();
    detail::add_workspace_commands();
    detail::add_plugin_commands();
  }
  return r;
}
}  // namespace

void register_command(CommandSpec cmd) {
  auto& r = command_registry();
  for (auto& c : r)
    if (c.name == cmd.name) {
      c = std::move(cmd);
      return;
    }
  r.push_back(std::move(cmd));
}

const std::vector<CommandSpec>& commands() { return command_registry(); }

const CommandSpec* find_command(const std::string& name) {
  for (const auto& c : commands())
    if (c.name == name) return &c;
  return nullptr;
}

}  // namespace rith::cli
