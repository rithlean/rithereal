// SPDX-License-Identifier: Apache-2.0
// rith scripts (`rith -f flow.tcl`): a small Tcl-style command language, so a
// flow can be written down and re-run the way Tessent dofiles and DC scripts are.
//
// What is supported (a subset of Tcl's rules):
//   - one command per line, or several separated by ';'; '#' starts a comment
//     where a command could start; a backslash at the end of a line continues it
//   - words are separated by spaces; "double quotes" group and substitute,
//     {braces} group literally (and may nest)
//   - $name, ${name} and $env(NAME) substitute variables; \n \t \\ \$ escapes
//   - built-ins: set, puts, source, foreach, cd, exit, read_liberty
//   - every rith command (stats, tpi, scan, atpg, run, ...) with its usual options
// Not supported: [command substitution], expressions, if/while, procs. Use a
// real Tcl script calling `rith` if you need those.
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>

#include "rith/cli.hpp"

namespace rith::cli {

namespace {

struct ScriptError : std::runtime_error {
  using std::runtime_error::runtime_error;
};

bool is_space(char c) { return c == ' ' || c == '\t' || c == '\r'; }
bool is_name(char c) {
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == ':';
}

// Reads one command at a time from a script text.
class Reader {
 public:
  Reader(const std::string& text, std::map<std::string, std::string>* vars) : s_(text), vars_(vars) {}
  int line() const { return line_; }        // line the last command started on
  // False at the end of the text.
  bool next(std::vector<std::string>& words) {
    words.clear();
    // Skip blank space, empty commands and comments.
    for (;;) {
      while (i_ < s_.size() && (is_space(s_[i_]) || s_[i_] == '\n' || s_[i_] == ';')) {
        if (s_[i_] == '\n') ++cur_;
        ++i_;
      }
      if (i_ + 1 < s_.size() && s_[i_] == '\\' && s_[i_ + 1] == '\n') {
        i_ += 2;
        ++cur_;
        continue;
      }
      if (i_ < s_.size() && s_[i_] == '#') {
        while (i_ < s_.size() && s_[i_] != '\n') {
          if (s_[i_] == '\\' && i_ + 1 < s_.size() && s_[i_ + 1] == '\n') ++cur_, ++i_;
          ++i_;
        }
        continue;
      }
      break;
    }
    if (i_ >= s_.size()) return false;
    line_ = cur_;
    for (;;) {
      // Space between words, including backslash-newline.
      for (;;) {
        while (i_ < s_.size() && is_space(s_[i_])) ++i_;
        if (i_ + 1 < s_.size() && s_[i_] == '\\' && s_[i_ + 1] == '\n') {
          i_ += 2;
          ++cur_;
          continue;
        }
        break;
      }
      if (i_ >= s_.size() || s_[i_] == '\n' || s_[i_] == ';') break;
      words.push_back(word());
    }
    return true;
  }

 private:
  [[noreturn]] void fail(const std::string& m) const { throw ScriptError(m); }

  std::string word() {
    const char c = s_[i_];
    if (c == '{') {
      std::string w = braced();
      if (i_ < s_.size() && !is_space(s_[i_]) && s_[i_] != '\n' && s_[i_] != ';')
        fail("extra characters after close-brace");
      return w;
    }
    if (c == '"') {
      ++i_;
      std::string w;
      while (i_ < s_.size() && s_[i_] != '"') substitute_one(w, true);
      if (i_ >= s_.size()) fail("missing closing quote");
      ++i_;
      if (i_ < s_.size() && !is_space(s_[i_]) && s_[i_] != '\n' && s_[i_] != ';')
        fail("extra characters after close-quote");
      return w;
    }
    std::string w;
    while (i_ < s_.size() && !is_space(s_[i_]) && s_[i_] != '\n' && s_[i_] != ';') {
      if (s_[i_] == '\\' && i_ + 1 < s_.size() && s_[i_ + 1] == '\n') break;
      substitute_one(w, false);
    }
    return w;
  }

  // {...}: literal, nested braces kept; backslash-newline becomes a space.
  std::string braced() {
    ++i_;
    int depth = 1;
    std::string w;
    while (i_ < s_.size()) {
      const char c = s_[i_];
      if (c == '\\' && i_ + 1 < s_.size()) {
        if (s_[i_ + 1] == '\n') {
          w += ' ';
          ++cur_;
          i_ += 2;
          while (i_ < s_.size() && is_space(s_[i_])) ++i_;
          continue;
        }
        w += c;
        w += s_[i_ + 1];
        i_ += 2;
        continue;
      }
      if (c == '\n') ++cur_;
      if (c == '{') ++depth;
      if (c == '}' && --depth == 0) {
        ++i_;
        return w;
      }
      w += c;
      ++i_;
    }
    fail("missing close-brace");
  }

  void substitute_one(std::string& w, bool quoted) {
    const char c = s_[i_];
    if (c == '\\' && i_ + 1 < s_.size()) {
      const char e = s_[i_ + 1];
      i_ += 2;
      switch (e) {
        case 'n': w += '\n'; break;
        case 't': w += '\t'; break;
        case '\n':
          ++cur_;
          w += ' ';
          while (i_ < s_.size() && is_space(s_[i_])) ++i_;
          break;
        default: w += e;
      }
      return;
    }
    if (c == '$') {
      ++i_;
      std::string name;
      if (i_ < s_.size() && s_[i_] == '{') {
        const auto end = s_.find('}', i_);
        if (end == std::string::npos) fail("missing close-brace for variable name");
        name = s_.substr(i_ + 1, end - i_ - 1);
        i_ = end + 1;
      } else {
        while (i_ < s_.size() && is_name(s_[i_])) name += s_[i_++];
        if (name.empty()) {  // a lone '$'
          w += '$';
          return;
        }
        if (i_ < s_.size() && s_[i_] == '(') {  // $env(NAME)
          const auto end = s_.find(')', i_);
          if (end == std::string::npos) fail("missing ')' after $" + name + "(");
          const std::string key = s_.substr(i_ + 1, end - i_ - 1);
          i_ = end + 1;
          if (name != "env" && name != "::env") fail("arrays other than env() are not supported: $" + name + "(" + key + ")");
          const char* v = std::getenv(key.c_str());
          if (!v) fail("no such environment variable '" + key + "'");
          w += v;
          return;
        }
      }
      const auto it = vars_->find(name);
      if (it == vars_->end()) fail("no such variable '" + name + "' (set it with 'set " + name + " ...' or --var)");
      w += it->second;
      return;
    }
    if (c == '[') fail("command substitution [...] is not supported in rith scripts");
    if (c == '\n' && quoted) ++cur_;
    w += c;
    ++i_;
  }

  const std::string& s_;
  std::map<std::string, std::string>* vars_;
  std::size_t i_ = 0;
  int cur_ = 1, line_ = 1;
};

// A Tcl list: words split by white space, {braces} and "quotes" group.
std::vector<std::string> split_list(const std::string& text) {
  std::map<std::string, std::string> none;
  std::string flat = text;
  for (auto& c : flat)
    if (c == '\n') c = ' ';
  Reader r(flat, &none);
  std::vector<std::string> words, all;
  while (r.next(words)) all.insert(all.end(), words.begin(), words.end());
  return all;
}

}  // namespace

int Session::run_script(const std::string& path) {
  std::string text;
  if (path == "-") {
    std::ostringstream ss;
    ss << std::cin.rdbuf();
    text = ss.str();
  } else {
    std::ifstream f(path);
    if (!f) {
      err_ << "error: cannot read script '" << path << "'\n";
      return 1;
    }
    std::ostringstream ss;
    ss << f.rdbuf();
    text = ss.str();
  }
  const std::string saved = vars.count("script_dir") ? vars["script_dir"] : std::string();
  const bool had = vars.count("script_dir") != 0;
  std::error_code ec;
  const auto dir = path == "-" ? std::filesystem::current_path(ec)
                               : std::filesystem::absolute(std::filesystem::path(path), ec).parent_path();
  vars["script_dir"] = dir.string();
  const int code = run_script_text(text, path == "-" ? "<stdin>" : path);
  if (had) vars["script_dir"] = saved;
  else vars.erase("script_dir");
  return code;
}

int Session::run_script_text(const std::string& text, const std::string& filename) {
  if (++script_depth_ > 32) {
    --script_depth_;
    err_ << "error: " << filename << ": scripts nested too deeply (a source loop?)\n";
    return 1;
  }
  struct Depth {
    int& d;
    ~Depth() { --d; }
  } depth{script_depth_};

  Reader reader(text, &vars);
  std::vector<std::string> w;
  int first_failure = 0;
  for (;;) {
    std::string where = filename;
    try {
      if (!reader.next(w)) break;
      where = filename + ":" + std::to_string(reader.line());
      if (w.empty()) continue;
      const std::string& cmd = w[0];
      int code = 0;
      if (cmd == "set") {
        if (w.size() == 2) {
          const auto it = vars.find(w[1]);
          if (it == vars.end()) throw ScriptError("no such variable '" + w[1] + "'");
          out() << it->second << "\n";
        } else if (w.size() == 3) {
          vars[w[1]] = w[2];
        } else {
          throw ScriptError("usage: set NAME VALUE");
        }
      } else if (cmd == "puts" || cmd == "echo") {
        const bool nonl = w.size() == 3 && w[1] == "-nonewline";
        if (w.size() != 2 && !nonl) throw ScriptError("usage: puts ?-nonewline? TEXT");
        out() << w.back() << (nonl ? "" : "\n");
        out().flush();
      } else if (cmd == "source") {
        if (w.size() != 2) throw ScriptError("usage: source FILE");
        std::filesystem::path p(w[1]);
        if (!std::filesystem::exists(p) && p.is_relative() && vars.count("script_dir"))
          p = std::filesystem::path(vars["script_dir"]) / p;  // relative to the calling script
        code = run_script(p.string());
      } else if (cmd == "foreach") {
        if (w.size() != 4) throw ScriptError("usage: foreach VAR LIST BODY");
        const std::string body = w[3];
        for (const auto& item : split_list(w[2])) {
          vars[w[1]] = item;
          const int c = run_script_text(body, where + " (foreach " + w[1] + "=" + item + ")");
          if (c) {
            code = c;
            if (!keep_going) break;
          }
        }
      } else if (cmd == "cd") {
        if (w.size() != 2) throw ScriptError("usage: cd DIR");
        std::filesystem::current_path(w[1]);
      } else if (cmd == "exit" || cmd == "quit") {
        if (w.size() > 2) throw ScriptError("usage: exit ?CODE?");
        exit_requested = true;
        return w.size() == 2 ? std::atoi(w[1].c_str()) : first_failure;
      } else if (cmd == "help") {
        if (w.size() > 2) throw ScriptError("usage: help ?COMMAND?");
        if (w.size() == 1) {
          out() << main_help() << "\nscript and shell commands:\n"
                << "  set NAME VALUE, puts TEXT, source FILE, foreach VAR LIST BODY, cd DIR,\n"
                << "  read_liberty FILE ..., read_sdc FILE ..., help ?COMMAND?, exit ?CODE?\n";
        } else if (const auto* c = find_command(w[1])) {
          out() << command_help(*c);
        } else {
          throw ScriptError("no command '" + w[1] + "'");
        }
      } else if (cmd == "read_sdc") {
        if (w.size() < 2) throw ScriptError("usage: read_sdc FILE ?FILE ...?");
        for (std::size_t k = 1; k < w.size(); ++k) add_session_sdc(w[k]);
      } else if (cmd == "read_liberty") {
        if (w.size() < 2) throw ScriptError("usage: read_liberty FILE ?FILE ...?");
        for (std::size_t k = 1; k < w.size(); ++k) add_session_library(w[k]);
      } else if (find_command(cmd)) {
        code = run_command(w);
        // (In the shell the command's own error line is enough.)
        if (code && filename != "shell")
          err_ << "error: " << where << ": '" << cmd << "' failed (exit code " << code << ")\n";
      } else {
        std::vector<std::string> all = {"set", "puts", "source", "foreach", "cd", "exit", "read_liberty", "read_sdc", "help"};
        for (const auto& c : commands()) all.push_back(c.name);
        const auto near = suggest(cmd, all);
        throw ScriptError("unknown command '" + cmd + "'" + (near.empty() ? "" : " (did you mean " + near + "?)"));
      }
      if (exit_requested) return code ? code : first_failure;
      if (code) {
        if (!first_failure) first_failure = code;
        if (!keep_going) return code;
      }
    } catch (const std::exception& e) {
      where = filename + ":" + std::to_string(reader.line());
      err_ << "error: " << where << ": " << e.what() << "\n";
      // A broken script line is a usage error; it stops the script even with --keep-going.
      return dynamic_cast<const ScriptError*>(&e) ? 2 : 1;
    }
  }
  return first_failure;
}

namespace {

// True when the text ends inside braces or quotes, or with a backslash.
bool incomplete(const std::string& t) {
  int depth = 0;
  bool quote = false;
  for (std::size_t i = 0; i < t.size(); ++i) {
    const char c = t[i];
    if (c == '\\') {
      if (i + 1 >= t.size() || (t[i + 1] == '\n' && i + 2 >= t.size())) return true;
      ++i;
      continue;
    }
    if (depth == 0 && c == '"') quote = !quote;
    else if (!quote && c == '{') ++depth;
    else if (!quote && c == '}' && depth > 0) --depth;
  }
  return depth > 0 || quote;
}

}  // namespace

int Session::run_shell(std::istream& in, bool interactive) {
  if (interactive)
    out_ << "rith " << version() << " shell. 'help' lists the commands, 'help atpg' one command, 'exit' leaves.\n";
  std::string buf, line;
  int last = 0;
  for (;;) {
    if (interactive) out_ << (buf.empty() ? "rith> " : "    > ") << std::flush;
    if (!std::getline(in, line)) break;
    buf += line;
    buf += '\n';
    if (incomplete(buf)) continue;
    last = run_script_text(buf, "shell");
    buf.clear();
    if (exit_requested) return last;
  }
  if (interactive) out_ << "\n";
  if (!buf.empty()) {
    err_ << "error: input ended inside braces or quotes\n";
    return 2;
  }
  return last;
}

}  // namespace rith::cli
