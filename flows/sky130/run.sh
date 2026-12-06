#!/usr/bin/env bash
# Sky130 HD scan flow: Yosys synthesis -> rith scan insertion -> OpenROAD
# place and route (with placement-aware scan chain reorder) -> rith checks on
# the routed netlist (chains still shift, mission mode unchanged, ATPG + STIL).
#
#   flows/sky130/run.sh                    # the gcd design that ships with ORFS
#   RTL="a.v b.v" TOP=mytop CLK=clk flows/sky130/run.sh
#
# Tools: by default Yosys and OpenROAD run in the OpenROAD-flow-scripts Docker
# image, which also holds the Sky130 HD platform files. To use tools on PATH
# instead: USE_DOCKER=0 ORFS=/path/to/OpenROAD-flow-scripts flows/sky130/run.sh
# rith comes from RITH (default build/rith). Exit code 0 only if every check
# passes; the numbers are in OUT_DIR/summary.txt.
set -euo pipefail

here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
repo="$(cd "$here/../.." && pwd)"

# Pinned so a run is reproducible; set ORFS_IMAGE=openroad/orfs:latest to try newer tools.
ORFS_IMAGE="${ORFS_IMAGE:-openroad/orfs@sha256:256680c3b7e7fb37492392cec904c85ea53224dbbd64c2e9b504abd8620e6253}"
USE_DOCKER="${USE_DOCKER:-1}"
RITH="${RITH:-$repo/build/rith}"
OUT_DIR="${OUT_DIR:-$PWD/sky130_out}"
TOP="${TOP:-gcd}"
CLK="${CLK:-clk}"
CLK_PERIOD="${CLK_PERIOD:-10}"
UTIL="${UTIL:-35}"
CHAINS="${CHAINS:-1}"

[[ -x "$RITH" ]] || { echo "rith not found at $RITH (build it, or set RITH)" >&2; exit 2; }
mkdir -p "$OUT_DIR"
OUT_DIR="$(cd "$OUT_DIR" && pwd)"
log() { printf '\n=== %s\n' "$*"; }

if [[ "$USE_DOCKER" == 1 ]]; then
  orfs_dir=/OpenROAD-flow-scripts
  # Run as the calling user so the files in OUT_DIR stay theirs.
  tool() {
    docker run --rm -u "$(id -u):$(id -g)" -e HOME=/tmp -v "$OUT_DIR:/work" -v "$here:/flow:ro" -w /work \
      -e LIB -e RTL -e TOP -e OUT -e PLATFORM_DIR -e NETLIST -e SCANDEF -e CLK -e CLK_PERIOD -e UTIL \
      "$ORFS_IMAGE" bash -c "source $orfs_dir/env.sh >/dev/null 2>&1; $*"
  }
  flow=/flow
else
  orfs_dir="${ORFS:?set ORFS to an OpenROAD-flow-scripts checkout (for the Sky130 HD platform files)}"
  tool() { (cd "$OUT_DIR" && bash -c "$*"); }
  flow="$here"
fi
export PLATFORM_DIR="$orfs_dir/flow/platforms/sky130hd"
lib_name=sky130_fd_sc_hd__tt_025C_1v80.lib

# The Liberty file and the design come from the platform (or the user).
if [[ "$USE_DOCKER" == 1 ]]; then
  cid=$(docker create "$ORFS_IMAGE")
  docker cp "$cid:$PLATFORM_DIR/lib/$lib_name" "$OUT_DIR/$lib_name" >/dev/null
  [[ -n "${RTL:-}" ]] || docker cp "$cid:$orfs_dir/flow/designs/src/gcd/gcd.v" "$OUT_DIR/gcd.v" >/dev/null
  docker rm "$cid" >/dev/null
else
  cp "$PLATFORM_DIR/lib/$lib_name" "$OUT_DIR/"
  [[ -n "${RTL:-}" ]] || cp "$orfs_dir/flow/designs/src/gcd/gcd.v" "$OUT_DIR/"
fi
if [[ -n "${RTL:-}" ]]; then
  rtl_in=""
  for f in $RTL; do cp "$f" "$OUT_DIR/"; rtl_in+="$(basename "$f") "; done
  RTL="$rtl_in"
else
  RTL=gcd.v
fi
export RTL TOP CLK CLK_PERIOD UTIL
cd "$OUT_DIR"
lib="$OUT_DIR/$lib_name"

log "1. Yosys: synthesize $TOP to Sky130 HD"
LIB=$lib_name OUT=${TOP}_syn.v tool "yosys -q -c $flow/synth.tcl" 2>&1 | grep -v 'Latch inferred' || true
[[ -s ${TOP}_syn.v ]] || { echo "synthesis failed" >&2; exit 1; }
grep -E 'cells$|Chip area' ${TOP}_syn.v.stat || true

log "2. rith: insert scan"
"$RITH" --lib "$lib" scan ${TOP}_syn.v -o ${TOP}_scan.v --chains "$CHAINS" \
  --def ${TOP}_scan.def --def-order ordered --stil ${TOP}_scan.spf --report ${TOP}_scan.rpt --json ${TOP}_scan.json

log "3. OpenROAD: floorplan, place, scan_opt, CTS, route"
NETLIST=${TOP}_scan.v SCANDEF=${TOP}_scan.def OUT=${TOP}_final \
  tool "openroad -no_init -no_splash -exit $flow/pnr.tcl" > openroad.log 2>&1 || {
  tail -30 openroad.log >&2; echo "OpenROAD failed, see $OUT_DIR/openroad.log" >&2; exit 1; }
grep -E '^RITH |DFT-0016|^Design area' openroad.log

log "4. rith: check the routed netlist"
"$RITH" --lib "$lib" chains ${TOP}_final.v --json chains_final.json
"$RITH" --lib "$lib" equiv ${TOP}_syn.v ${TOP}_final.v --tie test_se=0 --ignore test_se \
  $(for i in $(seq 1 "$CHAINS"); do echo "--ignore test_si$i --ignore test_so$i"; done) --json equiv_final.json
"$RITH" --lib "$lib" atpg ${TOP}_final.v --faults pins --stil ${TOP}_final.stil --testbench ${TOP}_final_tb.v \
  --json atpg_final.json

log "5. summary"
python3 - "$TOP" <<'PY'
import json, re, sys
top = sys.argv[1]
log = open("openroad.log").read()
num = lambda k: float(re.search(rf"^RITH {k} (\S+)", log, re.M).group(1))
# Detailed routing reports its count after every pass; the last one counts.
drt = re.findall(r"Number of violations = (\d+)", log)
drc = int(drt[-1]) if drt else -1
res = lambda f: json.load(open(f))["result"]
scan, chains, equiv, atpg = (res(f) for f in
                             (f"{top}_scan.json", "chains_final.json", "equiv_final.json", "atpg_final.json"))
before, after = num("scan_wire_length_rith_order"), num("scan_wire_length_after_scan_opt")
order_rith = [l.split()[0] for l in open(f"{top}_scan.def") if "( IN " in l]
order_final = [c["name"] for ch in chains["chains"] for c in ch["cells"]]
cls = atpg["fault_classes"]
checks = {
    "scan inserted, mission mode and shift checked": scan["mission_mode_ok"] and scan["shift_ok"],
    "scan_opt did not lengthen the chains": after <= before,
    "no routing DRC violations": drc == 0,
    "every scan flop still on a chain after routing": sorted(order_final) == sorted(order_rith),
    "routed netlist matches synthesis in mission mode": equiv["equivalent"],
    "ATPG on the routed netlist has no aborted faults": atpg["aborted"] == 0,
}
rows = [
    ("design", top),
    ("scan flops / chains", f'{scan["scan_flops"]} / {len(scan["chains"])}'),
    ("scan wire, rith order (um)", f"{before:.1f}"),
    ("scan wire, after scan_opt (um)", f"{after:.1f} ({100 * (after - before) / before:+.0f}%)"),
    ("chain order changed by scan_opt", "yes" if order_final != order_rith else "no"),
    ("routing DRC violations", drc),
    ("worst setup / hold slack (ns)", f'{num("wns"):.2f} / {num("whs"):.2f}'),
    ("ATPG on routed netlist", f'{atpg["patterns"]} patterns, test coverage {cls["test_coverage_pct"]:.2f}% '
                               f'(DS {cls["DS"]}, DI {cls["DI"]}, UD {cls["UD"]}, AU {cls["AU"]}, ND {cls["ND"]})'),
] + [(("PASS " if ok else "FAIL ") + name, "") for name, ok in checks.items()]
w = max(len(r[0]) for r in rows)
text = "\n".join(f"{k:<{w}}  {v}".rstrip() for k, v in rows)
print(text)
open("summary.txt", "w").write(text + "\n")
sys.exit(0 if all(checks.values()) else 1)
PY
