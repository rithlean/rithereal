// SPDX-License-Identifier: Apache-2.0
// A rith session: runs commands, collects their reports, and the top-level
// `rith ...` dispatch (one command, or a script with -f).
#include <cstdarg>
#include <cstdio>
#include <fstream>
#include <iostream>
#include <streambuf>
#ifdef _WIN32
#include <io.h>
#define RITH_ISATTY(fd) _isatty(fd)
#else
#include <unistd.h>
#define RITH_ISATTY(fd) isatty(fd)
#endif

#include "rith/cli.hpp"
#include "rith/plugin.hpp"

namespace rith::cli {

namespace {
struct NullBuf : std::streambuf {
  int overflow(int c) override { return c; }
};
struct NullStream : std::ostream {
  NullBuf buf;
  NullStream() : std::ostream(&buf) {}
};
}  // namespace

Session::Session(std::ostream& out, std::ostream& err)
    : out_(out), err_(err), null_(std::make_unique<NullStream>()) {}
Session::~Session() = default;

std::ostream& Session::out() { return silent_ ? *null_ : out_; }

void Session::print(const char* fmt, ...) {
  if (silent_) return;
  char small[512];
  va_list ap;
  va_start(ap, fmt);
  va_list ap2;
  va_copy(ap2, ap);
  const int n = std::vsnprintf(small, sizeof small, fmt, ap);
  va_end(ap);
  if (n < 0) {
    va_end(ap2);
    return;
  }
  if (static_cast<std::size_t>(n) < sizeof small) {
    out_.write(small, n);
  } else {
    std::string big(static_cast<std::size_t>(n) + 1, '\0');
    std::vsnprintf(big.data(), big.size(), fmt, ap2);
    out_.write(big.data(), n);
  }
  va_end(ap2);
}

void Session::warn(const std::string& message) {
  err_ << "warning: " << message << "\n";
  if (report_.kind() == Json::Kind::Object) report_["warnings"].push_back(message);
}

void Session::wrote(const std::string& path, const std::string& note) {
  if (!silent_) out_ << "wrote " << path << note << "\n";
  if (report_.kind() == Json::Kind::Object) report_["files"].push_back(path);
}

const Library& Session::load_library(const std::string& path) {
  auto it = lib_cache_.find(path);
  if (it == lib_cache_.end()) it = lib_cache_.emplace(path, read_liberty_file(path)).first;
  return it->second;
}

void Session::add_session_library(const std::string& path) {
  load_library(path);  // read it now, so a bad file fails here
  session_libs_.push_back(path);
}

const Sdc& Session::load_sdc(const std::string& path) {
  auto it = sdc_cache_.find(path);
  if (it == sdc_cache_.end()) it = sdc_cache_.emplace(path, read_sdc_file(path)).first;
  return it->second;
}

void Session::add_session_sdc(const std::string& path) {
  merge_into(sdc_, load_sdc(path));  // read it now, so a bad file fails here
  session_sdcs_.push_back(path);
}

int Session::run_command(const std::vector<std::string>& tokens) {
  if (tokens.empty()) return 0;
  const std::string& name = tokens[0];
  const CommandSpec* cmd = find_command(name);
  if (!cmd) {
    std::vector<std::string> all;
    for (const auto& c : commands()) all.push_back(c.name);
    const auto near = suggest(name, all);
    err_ << "error: unknown command '" << name << "'" << (near.empty() ? "" : " (did you mean " + near + "?)")
         << "; see 'rith --help'\n";
    return 2;
  }
  const std::vector<std::string> rest(tokens.begin() + 1, tokens.end());
  for (const auto& t : rest) {
    if (t == "--") break;
    if (t == "-h" || t == "--help") {
      out_ << command_help(*cmd);
      return 0;
    }
  }
  Args a;
  try {
    a = parse_args(*cmd, rest);
  } catch (const UsageError& e) {
    err_ << "error: " << e.what() << "\n";
    Json r = Json::object();
    r["rith_version"] = version();
    r["command"] = name;
    Json& ja = r["args"] = Json::array();
    for (const auto& t : rest) ja.push_back(t);
    r["exit_code"] = 2;
    r["error"] = e.what();
    history.push_back(std::move(r));
    return 2;
  }

  const std::string json = a.text("--json");
  const bool was_silent = silent_;
  silent_ = quiet || a.has("--quiet") || json == "-";
  report_ = Json::object();
  report_["rith_version"] = version();
  report_["command"] = name;
  Json& jargs = report_["args"] = Json::array();
  for (const auto& t : rest) jargs.push_back(t);
  report_["exit_code"] = 0;
  report_["libraries"] = Json::array();
  report_["warnings"] = Json::array();
  report_["files"] = Json::array();
  report_["result"] = Json::object();

  int code = 0;
  try {
    lib_ = Library();
    for (const auto& p : session_libs_) merge_into(lib_, Library(load_library(p)));
    for (const auto& p : a.all("--lib")) merge_into(lib_, Library(load_library(p)));
    for (const auto& p : session_libs_) report_["libraries"].push_back(p);
    for (const auto& p : a.all("--lib")) report_["libraries"].push_back(p);
    once_.clear();
    sdc_ = Sdc();
    for (const auto& p : session_sdcs_) merge_into(sdc_, load_sdc(p));
    for (const auto& p : a.all("--sdc")) merge_into(sdc_, load_sdc(p));
    code = cmd->run(*this, a);
  } catch (const UsageError& e) {
    err_ << "error: " << e.what() << "\n";
    report_["error"] = e.what();
    code = 2;
  } catch (const std::exception& e) {
    err_ << "error: " << e.what() << "\n";
    report_["error"] = e.what();
    code = 1;
  }
  report_["exit_code"] = code;
  if (!json.empty()) {
    if (json == "-") {
      out_ << report_.dump() << "\n";
    } else {
      std::ofstream f(json);
      f << report_.dump() << "\n";
      if (!f) {
        err_ << "error: cannot write '" << json << "'\n";
        if (!code) code = 1;
      } else if (!silent_) {
        out_ << "wrote " << json << "\n";
      }
    }
  }
  history.push_back(report_);
  report_ = Json();
  silent_ = was_silent;
  return code;
}

// ---- rith ... ----
int main(const std::vector<std::string>& args, std::ostream& out, std::ostream& err) {
  Session s(out, err);
  if (args.empty()) {
    err << main_help();
    return 2;
  }
  std::string script, json;
  bool have_script = false;
  std::vector<std::string> pre;  // global options before the command
  std::size_t i = 0;
  std::size_t cmd_at = args.size();
  try {
    plugin::load_from_environment();
  } catch (const std::exception& e) {
    err << "error: " << e.what() << "\n";
    return 1;
  }
  try {
    for (; i < args.size(); ++i) {
      const std::string& t = args[i];
      auto value = [&]() -> const std::string& {
        if (i + 1 >= args.size()) throw UsageError(t + " needs a value");
        return args[++i];
      };
      if (t == "--version" || t == "-V") {
        out << "rith " << version() << "\n";
        return 0;
      }
      if (t == "-h" || t == "--help") {
        out << main_help();
        return 0;
      }
      if (t == "help") {
        if (i + 1 >= args.size()) {
          out << main_help();
          return 0;
        }
        if (const auto* c = find_command(args[i + 1])) {
          out << command_help(*c);
          return 0;
        }
        return s.run_command({args[i + 1]});  // unknown: the usual message
      }
      if (t == "shell") {
        cmd_at = i;
        break;
      }
      if (t == "-f" || t == "--file") {
        script = value();
        have_script = true;
      } else if (t == "--var") {
        const std::string v = value();
        const auto eq = v.find('=');
        if (eq == std::string::npos || eq == 0) throw UsageError("--var expects NAME=VALUE, got '" + v + "'");
        s.vars[v.substr(0, eq)] = v.substr(eq + 1);
      } else if (t == "--plugin") {
        const std::string file = value();
        try {
          plugin::load(file);
        } catch (const std::exception& e) {
          err << "error: " << e.what() << "\n";
          return 1;
        }
      } else if (t == "--keep-going") {
        s.keep_going = true;
      } else if (t == "--lib" || t == "--sdc") {
        pre.push_back(t);
        pre.push_back(value());
      } else if (t == "--json") {
        json = value();
      } else if (t == "-q" || t == "--quiet") {
        s.quiet = true;
      } else if (find_command(t)) {
        cmd_at = i;
        break;
      } else if (t.size() > 1 && t[0] == '-') {
        throw UsageError("unknown option '" + t + "' (options of a command go after its name; see 'rith --help')");
      } else {
        return s.run_command({t});  // unknown command: the usual message
      }
    }
    if (have_script && cmd_at < args.size())
      throw UsageError("give either a script (-f) or a command, not both");
    if (!have_script && cmd_at == args.size()) throw UsageError("no command given; see 'rith --help'");
    if (!have_script && s.keep_going) throw UsageError("--keep-going is for scripts (rith -f flow.tcl)");
    if (!have_script && !s.vars.empty() && !(cmd_at < args.size() && args[cmd_at] == "shell"))
      throw UsageError("--var is for scripts and the shell (rith -f flow.tcl, rith shell)");
  } catch (const UsageError& e) {
    err << "error: " << e.what() << "\n";
    return 2;
  }

  const bool shell = cmd_at < args.size() && args[cmd_at] == "shell";
  if (shell) {
    if (cmd_at + 1 < args.size()) {
      err << "error: unexpected argument '" << args[cmd_at + 1] << "' for 'rith shell'\n";
      return 2;
    }
    try {
      for (std::size_t k = 0; k + 1 < pre.size(); k += 2)
        pre[k] == "--lib" ? s.add_session_library(pre[k + 1]) : s.add_session_sdc(pre[k + 1]);
    } catch (const std::exception& e) {
      err << "error: " << e.what() << "\n";
      return 1;
    }
    return s.run_shell(std::cin, RITH_ISATTY(0) != 0);
  }

  if (!have_script) {
    std::vector<std::string> tokens = {args[cmd_at]};
    tokens.insert(tokens.end(), pre.begin(), pre.end());
    if (!json.empty()) tokens.insert(tokens.end(), {"--json", json});
    tokens.insert(tokens.end(), args.begin() + static_cast<std::ptrdiff_t>(cmd_at) + 1, args.end());
    return s.run_command(tokens);
  }

  try {
    for (std::size_t k = 0; k + 1 < pre.size(); k += 2)
        pre[k] == "--lib" ? s.add_session_library(pre[k + 1]) : s.add_session_sdc(pre[k + 1]);
  } catch (const std::exception& e) {
    err << "error: " << e.what() << "\n";
    return 1;
  }
  if (json == "-") s.quiet = true;
  const int code = s.run_script(script);
  if (!json.empty()) {
    Json r = Json::object();
    r["rith_version"] = version();
    r["script"] = script;
    r["exit_code"] = code;
    Json& cmds = r["commands"] = Json::array();
    for (auto& h : s.history) cmds.push_back(h);
    if (json == "-") {
      out << r.dump() << "\n";
    } else {
      std::ofstream f(json);
      f << r.dump() << "\n";
      if (!f) {
        err << "error: cannot write '" << json << "'\n";
        return code ? code : 1;
      }
    }
  }
  return code;
}

}  // namespace rith::cli
