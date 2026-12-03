// SPDX-License-Identifier: Apache-2.0
// The `rith` command line as a library: option parsing, help text, JSON
// reports, the script runner (`rith -f flow.tcl`) and the `rith run` flow.
//
// Commands and flow steps live in registries, so new ones (a research TPI
// method, a new pattern writer) can be added without touching the parser,
// the help text or the script runner. This is the hook a plugin API will use;
// it is not a stable interface yet.
#pragma once

#include <cstddef>
#include <functional>
#include <iosfwd>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

#include "rith/design.hpp"
#include "rith/liberty.hpp"
#include "rith/netlist.hpp"
#include "rith/scan.hpp"
#include "rith/sdc.hpp"

namespace rith::cli {

// ---- JSON values (reports) ----
class Json {
 public:
  enum class Kind { Null, Bool, Integer, Number, String, Array, Object };
  Json() = default;
  Json(std::nullptr_t) {}
  Json(bool b) : kind_(Kind::Bool), bool_(b) {}
  template <class T, std::enable_if_t<std::is_integral_v<T> && !std::is_same_v<T, bool>, int> = 0>
  Json(T v) : kind_(Kind::Integer), int_(static_cast<long long>(v)) {}
  template <class T, std::enable_if_t<std::is_floating_point_v<T>, int> = 0>
  Json(T v) : kind_(Kind::Number), num_(static_cast<double>(v)) {}
  Json(const char* s) : kind_(Kind::String), str_(s) {}
  Json(std::string s) : kind_(Kind::String), str_(std::move(s)) {}
  static Json array() { Json j; j.kind_ = Kind::Array; return j; }
  static Json object() { Json j; j.kind_ = Kind::Object; return j; }

  Kind kind() const { return kind_; }
  bool is_null() const { return kind_ == Kind::Null; }
  // Object access; a null value becomes an object. Keys keep insertion order.
  Json& operator[](const std::string& key);
  const Json* find(const std::string& key) const;
  // Array append; a null value becomes an array.
  void push_back(Json v);
  std::size_t size() const;
  const Json& at(std::size_t i) const { return items_.at(i).second; }
  const std::vector<std::pair<std::string, Json>>& items() const { return items_; }

  bool as_bool() const { return bool_; }
  long long as_int() const { return kind_ == Kind::Number ? static_cast<long long>(num_) : int_; }
  double as_number() const { return kind_ == Kind::Integer ? static_cast<double>(int_) : num_; }
  const std::string& as_string() const { return str_; }

  std::string dump(int indent = 2) const;
  static Json parse(const std::string& text);  // throws std::runtime_error

 private:
  void dump_to(std::string& out, int indent, int depth) const;
  Kind kind_ = Kind::Null;
  bool bool_ = false;
  long long int_ = 0;
  double num_ = 0;
  std::string str_;
  std::vector<std::pair<std::string, Json>> items_;  // array: keys empty
};

// ---- commands and their options ----
struct OptionSpec {
  std::string name;   // "--points", or "-o"
  std::string value;  // placeholder such as "K" or "FILE"; empty for a flag
  std::string help;
  std::string def;    // default, shown in the help text only
  bool repeat = false;
  std::vector<std::string> aliases;
};

// A command line that does not make sense: exit code 2.
struct UsageError : std::runtime_error {
  using std::runtime_error::runtime_error;
};

class Args {
 public:
  std::vector<std::string> pos;   // positional arguments
  std::vector<std::string> raw;   // the tokens as given
  bool has(const std::string& name) const { return values_.count(name) != 0; }
  std::string text(const std::string& name, const std::string& fallback = "") const;
  std::size_t count(const std::string& name, std::size_t fallback) const;  // a whole number
  std::vector<std::string> all(const std::string& name) const;
  std::map<std::string, bool> ties(const std::string& name = "--tie") const;  // NAME=0|1
  void set(const std::string& name, std::string value) { values_[name].push_back(std::move(value)); }
  void clear(const std::string& name) { values_.erase(name); }

 private:
  std::map<std::string, std::vector<std::string>> values_;
};

class Session;
struct CommandSpec {
  std::string name;
  std::string args;      // positional part of the usage line, e.g. "<netlist>"
  std::string summary;   // one line for `rith --help`
  std::string details;   // paragraph for `rith help <name>`
  std::string group;     // section in `rith --help`
  std::size_t min_args = 0, max_args = 0;
  std::vector<OptionSpec> options;
  std::vector<std::string> examples;
  std::function<int(Session&, const Args&)> run;
};

// Options every command accepts, anywhere on its line.
const std::vector<OptionSpec>& global_options();
Args parse_args(const CommandSpec& cmd, const std::vector<std::string>& tokens);
std::string command_help(const CommandSpec& cmd);
std::string main_help();
std::string version();
// The closest name within a small edit distance, or empty.
std::string suggest(const std::string& word, const std::vector<std::string>& candidates);

void register_command(CommandSpec cmd);
const std::vector<CommandSpec>& commands();
const CommandSpec* find_command(const std::string& name);

// ---- the design being worked on: `rith run`, and the shell's loaded design ----
struct AtpgState;  // the last ATPG run (internal)
struct FlowState {
  const Args* args = nullptr;
  std::string input;      // netlist given on the command line
  std::string out_dir;    // every file goes here
  std::string base;       // file name stem for outputs
  bool design_mode = false;  // Verilog with a library: real cells, scan insertion, STIL
  Design design;          // design mode: the netlist as it is edited
  Netlist netlist;        // netlist mode: the current netlist (full-scan view)
  std::optional<ScanResult> scan;  // set by the scan step
  std::string tp_enable;  // set by the tpi step when points were inserted
  Json steps = Json::object();     // per-step results for the report
  bool failed = false;    // a check failed; later steps do not run
  bool write_files = true;  // false in a session: files are written by `save`
  std::size_t tp_points = 0;           // test points inserted so far
  std::vector<std::string> history;    // what was done to it, e.g. "tpi 8 points"
  std::shared_ptr<AtpgState> atpg;     // set by the atpg step
  bool params_checked = false;         // `rith run` checked -param against every step's methods
  std::string path(const std::string& suffix) const;  // out_dir/base + suffix
};

// ---- a session: output, libraries, the current report ----
class Session {
 public:
  Session(std::ostream& out, std::ostream& err);
  ~Session();

  // Text output (silenced by --quiet or --json -).
  void print(const char* fmt, ...)
#if defined(__GNUC__)
      __attribute__((format(printf, 2, 3)))
#endif
      ;
  std::ostream& out();
  std::ostream& err() { return err_; }
  void warn(const std::string& message);   // "warning: ..." and into the report
  void wrote(const std::string& path, const std::string& note = "");  // "wrote path" and into the report

  // Cell libraries: those read by the script (`read_liberty`) plus the
  // current command's --lib files. Null when there are none.
  const Library* library() const { return lib_.cells.empty() ? nullptr : &lib_; }
  void add_session_library(const std::string& path);

  // Constraints: SDC files read by the script (`read_sdc`, `load --sdc`) plus
  // the current command's --sdc files. Null when there are none.
  const Sdc* sdc() const { return sdc_.empty() ? nullptr : &sdc_; }
  void add_session_sdc(const std::string& path);
  // True the first time `key` is seen in the current command (for notes and
  // warnings that several steps would otherwise repeat).
  bool first_time(const std::string& key) { return once_.insert(key).second; }

  // The current command's report; commands put their results in result().
  Json& result() { return report_["result"]; }

  // Runs one command line ("atpg x.bench --stil p.stil"); handles --help,
  // --json, --quiet and --lib. Returns the exit code; errors are printed.
  int run_command(const std::vector<std::string>& tokens);
  // Runs a script file; see script.cpp for the language.
  int run_script(const std::string& path);
  int run_script_text(const std::string& text, const std::string& filename);
  // Interactive shell (`rith shell`): reads commands from `in` until exit or
  // end of input; a failed command does not end it. Same language as scripts.
  int run_shell(std::istream& in, bool interactive);

  std::map<std::string, std::string> vars;  // script variables
  bool keep_going = false;                  // scripts: continue after a failed command
  std::vector<Json> history;                // reports of every command run in this session
  bool quiet = false;
  bool exit_requested = false;              // set by the `exit` command

  // The design loaded with `load` (shell and scripts), its named checkpoints,
  // and every ATPG run on it, for `compare`.
  std::unique_ptr<FlowState> work;
  std::map<std::string, FlowState> checkpoints;
  std::vector<Json> runs;

 private:
  const Library& load_library(const std::string& path);
  const Sdc& load_sdc(const std::string& path);
  std::ostream& out_;
  std::ostream& err_;
  std::unique_ptr<std::ostream> null_;
  bool silent_ = false;
  std::vector<std::string> session_libs_;
  std::map<std::string, Library> lib_cache_;
  Library lib_;
  std::vector<std::string> session_sdcs_;
  std::map<std::string, Sdc> sdc_cache_;
  Sdc sdc_;
  std::set<std::string> once_;
  Json report_;
  int script_depth_ = 0;
};

// ---- `rith run`: an ordered list of named steps ----
struct FlowStep {
  std::string name;
  std::string summary;
  std::vector<OptionSpec> options;  // offered by `rith run`
  std::function<void(Session&, FlowState&)> run;
};
void register_flow_step(FlowStep step);
const std::vector<FlowStep>& flow_steps();
std::string default_flow();  // "tpi,scan,atpg"

// The whole program: `rith ...` with argv[1..].
int main(const std::vector<std::string>& args, std::ostream& out, std::ostream& err);

}  // namespace rith::cli
