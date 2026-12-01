# Plugins

A plugin is a shared library (`.so` on Linux, `.dylib` on macOS, `.dll` on
Windows) that adds research methods to `rith` without changing rith's source.
You write only the method itself. rith does everything around it: reading the
netlist (ISCAS `.bench`, Yosys, Design Compiler and Genus Verilog with a
Liberty library), putting test points in with library cells, the mission-mode
check, fault simulation, ATPG, STIL, the JSON report, and `compare` in the shell.

Source files: `include/rith/plugin.hpp` (the whole API), `src/cli/plugin.cpp`
(registry, loader, `plugin` and `plugins` commands), `plugins/example/` (an
example to copy).

## What a plugin can add

| Slot | What you write | How it is used |
|---|---|---|
| `TpiMethod` | `select(request, ctx)`: returns test points (net, observe / control-0 / control-1) | `rith tpi -method NAME`, `rith run --tpi-method NAME` |
| `AtpgHeuristic` | `order_faults(...)`: the order PODEM targets faults in; and/or `seed_patterns(...)`: tests to try before PODEM | `rith atpg -heuristic NAME` |
| `FaultListMethod` | `build(netlist, ctx)`: the stuck-at faults that count, with weights | `rith atpg -faults NAME` |
| command | a `cli::CommandSpec` | `rith NAME ...` |
| `run` step | a `cli::FlowStep` | `rith run --steps tpi,NAME,scan,atpg` |

Every method declares its parameters (`Param`), and users set them with
`-param NAME=VALUE`. An unknown parameter is an error that names the ones the
method takes. `rith plugins` lists every method and parameter, built-in ones too:
rith's own COP-greedy TPI (`greedy`) is registered through the same registry.

```mermaid
flowchart LR
  P["your plugin<br/>RITH_PLUGIN(...)"] -->|registers| R["registry<br/>(plugin.cpp)"]
  R --> T["tpi -method"]
  R --> A["atpg -heuristic / -faults"]
  R --> C["new commands, run steps"]
  T --> CHK["rith checks the points,<br/>inserts them, fault-simulates"]
  A --> ENG["run_atpg hooks:<br/>fault_list, seed_patterns, fault_order"]
  CHK & ENG --> REP["same output, --json report,<br/>compare table"]
```

## What rith checks

- **Test points**: every point must be on a net a point can go on (not an input,
  constant, clock, or a net inside a library cell), of a kind the user allowed,
  not given twice, with at most one control point per net, and no more than the
  `-points` budget. The first bad point is reported by name, and nothing is inserted.
  Points are then scored with the same COP cost (expected escapes after N random
  patterns) and the same before/after fault simulation as the built-in method,
  so the numbers are comparable. The built-in greedy method's own cost also counts
  fault-simulation re-aiming, so compare methods on the fault simulation lines.
- **Fault order**: indices outside the list and repeats are ignored; faults left
  out are targeted afterwards. Any order gives a complete run.
- **Seed patterns**: each must have one value per input then per flop; `-1` bits
  are filled at random and held inputs (`-tie`, scan enable) are forced.
- **Fault lists**: every fault must be on a gate and pin that exist; the
  uncollapsed count is the sum of the weights.

## Writing one

```cpp
#include "rith/plugin.hpp"

using namespace rith;

std::vector<TestPoint> my_points(const plugin::TpiRequest& req, plugin::Context& ctx) {
  const Netlist& nl = *req.netlist;           // full-scan view
  const int depth = static_cast<int>(ctx.params.integer("depth", 3));
  std::vector<TestPoint> out;
  for (GateId g = 0; g < nl.size() && out.size() < req.max_points; ++g)
    if (req.may_use(g) && /* your rule */ true) out.push_back({g, TpKind::Observe});
  (*ctx.report)["depth"] = depth;            // shows up in --json under "plugin"
  ctx.print("my-tpi: done");                  // text output (silenced by -q)
  return out;
}

RITH_PLUGIN("my-tpi", "0.1", "TPI from my paper") {
  registry.add_tpi_method({"my-tpi", "one line for rith plugins", "",
                           {{"depth", "N", "how far to look", "3"}}, my_points});
}
```

Build it inside the rith tree by adding one line to `CMakeLists.txt`:

```cmake
rith_add_plugin(my_tpi plugins/my_tpi/my_tpi.cpp)   # -> build/plugins/my_tpi.so
```

or on its own against a rith build:

```sh
g++ -std=c++20 -O2 -shared -fPIC -I rithereal/include my_tpi.cpp \
    -L build-wsl -lrith_cli -lrith_core -o my_tpi.so
```

## Using one

```sh
rith --plugin ./my_tpi.so plugins                     # what it adds
rith --plugin ./my_tpi.so tpi s9234.bench -method my-tpi -points 8 -param depth=4
export RITH_PLUGINS=$PWD/my_tpi.so                    # load it every time (';' between files on Windows)
```

The research loop in the shell or a script: same design, same checks, one table.

```tcl
plugin ./my_tpi.so
load s9234.bench
checkpoint base
tpi -points 8
atpg
restore base
tpi -points 8 -method my-tpi
atpg
compare
```

```
  #  state                                        points chains  coverage ...
  1  s9234 > tpi 8 points                              8      0    94.64% ...
  2  s9234 > tpi my-tpi 8 points                       8      0    ...
```

## Compatibility

A plugin is C++ compiled against rith's headers, as Yosys plugins are, so build
it with the same compiler family and the same rith version it runs with. The
entry point carries `kApiVersion` and the C++ library it was built with; rith
refuses a plugin whose numbers differ with a message, not a crash. `kApiVersion`
goes up whenever a slot changes in a way old plugins would not survive.

To share rith's code with plugins at run time, `rith_core` and `rith_cli` are
shared libraries (`-DRITH_PLUGINS=OFF` builds them static, without plugin support).

Every slot takes and returns plain data (a `Netlist`, `TestPoint`s, fault indices,
`TestCube`s) and `std::function`s, so the same slots can be filled from Python
once rith has Python bindings.

## Not in version 1

- Fault models that need their own simulation (transition, bridging). A
  `FaultListMethod` chooses stuck-at faults only.
- Changing PODEM's inner choices (backtrace, D-frontier). Fault order and seed
  patterns are the hooks for now.
