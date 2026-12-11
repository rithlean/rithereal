#!/usr/bin/env bash
# Proves rith's netlist readers and writers keep the logic, with a formal
# equivalence check in Yosys (equiv_make / equiv_simple / equiv_induct), not
# random simulation. Flops are matched by name, so this is the full-scan view:
# the combinational logic between flops, ports and flops must be identical.
#
# For each .bench file:
#   gold  = tests/equiv/bench2v.py (an independent translator, no rith code)
#   a.v   = rith convert x.bench a.v       gold == a.v   (.bench reader, Verilog writer)
#   b.v   = rith convert a.v b.v           a.v  == b.v   (Verilog reader, Verilog writer)
#   c.bench = rith convert a.v c.bench     gold == bench2v(c.bench)  (.bench writer)
#
# For each structural .v netlist (Yosys generic cells, or cells of --lib LIB):
#   k.v   = rith convert x.v k.v --cells   x.v  == k.v   (Design reader/writer: scan's path)
#   p.v   = rith convert x.v p.v [--lib]   x.v  == p.v   (elaboration into primitives)
#
# usage: tests/equiv/yosys_roundtrip.sh RITH [--lib LIB] FILE...
# needs yosys and python3 on PATH. Exit code 1 if any check fails.
set -euo pipefail

rith=$(cd "$(dirname "$1")" && pwd)/$(basename "$1")
shift
lib=""
if [ "${1:-}" = "--lib" ]; then lib=$(cd "$(dirname "$2")" && pwd)/$(basename "$2"); shift 2; fi
[ $# -gt 0 ] || { echo "usage: $0 RITH [--lib LIB] FILE..." >&2; exit 2; }
here=$(cd "$(dirname "$0")" && pwd)
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
failed=0 checks=0

# Top module of a Verilog file: the first module that is not a rith helper.
top_of() { grep -oE '^\s*module\s+[^ (;]+' "$1" | awk '{print $2}' | grep -v '^rith_' | head -1; }

# Yosys commands that load one side: read, elaborate, flatten the cells into
# logic (hierarchy -check fails on a cell without a model). Then:
#  - rename -hide: names from inside the cells (a flop's IQ, a pin "_1660_.A")
#    become private, so every net keeps the netlist's own name and the flops
#    of both sides match by name;
#  - async2sync: an asynchronous clear or preset also forces the flop's
#    output, so a flop that lost (or gained) its asynchronous reset differs;
#  - splitnets: buses become bits named "a[3]", as rith names them.
# A third argument "strict": implicit nets are an error (for rith's output).
load() {
  local file=$1 top=$2 auto=""
  [ "${3:-}" = strict ] && auto="-noautowire"
  # Models for every cell, so that nothing is a black box: Yosys's own
  # generic cells ($_AND_, $_DFF_PN0_, ...) and the Liberty library's.
  echo "read_verilog +/simcells.v"
  if [ -n "$lib" ]; then echo "read_liberty -ignore_miss_func $lib"; fi
  echo "read_verilog $auto $file"
  echo "hierarchy -check -top $top; proc; flatten; rename -hide w:* a:hdlname %i"
  echo "async2sync; opt_clean; splitnets -ports; splitnets"
}

# equiv NAME GOLD GATE: formal check that GATE implements GOLD.
equiv() {
  local name=$1 gold=$2 gate=$3 top ys log
  top=$(top_of "$gold")
  ys=$work/check$checks.ys log=$work/check$checks.log  # names without spaces
  {
    load "$gold" "$top"; echo "rename -top gold; design -stash gold"
    load "$gate" "$top" strict; echo "rename -top gate; design -stash gate"
    echo "design -copy-from gold -as gold gold; design -copy-from gate -as gate gate"
    echo "equiv_make gold gate equiv; hierarchy -top equiv"
    echo "equiv_simple -seq 2; equiv_induct -seq 2; equiv_status -assert"
  } >"$ys"
  checks=$((checks + 1))
  if (cd "$work" && yosys -q -l "$(basename "$log")" -s "$(basename "$ys")") >/dev/null 2>"$work/yosys.err"; then
    echo "ok    $name: $(grep -oE 'Found [0-9]+ \$equiv cells' "$log" | tail -1 | grep -oE '[0-9]+') signals proven equal"
  else
    echo "FAIL  $name:"; { grep -E 'ERROR|Unproven|unproven' "$log" 2>/dev/null || tail -3 "$work/yosys.err"; } | head -8 | sed 's/^/        /'
    failed=1
  fi
}

lib_opt=()
[ -n "$lib" ] && lib_opt=(--lib "$lib")

# run NAME CMD...: a rith step; on error the circuit's checks are skipped.
run() {
  local name=$1; shift
  if ! "$@" >"$work/step.log" 2>&1; then
    echo "FAIL  $name: $(tail -1 "$work/step.log")"; failed=1; checks=$((checks + 1)); return 1
  fi
}

for f in "$@"; do
  f=$(cd "$(dirname "$f")" && pwd)/$(basename "$f")  # Yosys runs in $work
  n=$(basename "${f%.*}")
  case "$f" in
    *.bench)
      python3 "$here/bench2v.py" "$f" "$work/$n.gold.v" "$n"
      run "$n bench->v" "$rith" convert "$f" "$work/$n.a.v" || continue
      run "$n v->v" "$rith" convert "$work/$n.a.v" "$work/$n.b.v" || continue
      run "$n v->bench" "$rith" convert "$work/$n.a.v" "$work/$n.c.bench" || continue
      python3 "$here/bench2v.py" "$work/$n.c.bench" "$work/$n.c.v" "$n"
      equiv "$n bench->v" "$work/$n.gold.v" "$work/$n.a.v"
      equiv "$n v->v" "$work/$n.a.v" "$work/$n.b.v"
      equiv "$n v->bench" "$work/$n.gold.v" "$work/$n.c.v"
      ;;
    *.v)
      run "$n v->v keep cells" "$rith" convert "$f" "$work/$n.k.v" --cells &&
        equiv "$n v->v keep cells" "$f" "$work/$n.k.v"
      run "$n v->v primitives" "$rith" "${lib_opt[@]}" convert "$f" "$work/$n.p.v" &&
        equiv "$n v->v primitives" "$f" "$work/$n.p.v"
      ;;
    *) echo "skip  $f: not .bench or .v" ;;
  esac
done

echo "$checks checks, $([ $failed = 0 ] && echo 'all proven' || echo 'some FAILED')"
exit $failed
