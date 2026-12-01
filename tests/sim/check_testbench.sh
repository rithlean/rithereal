#!/usr/bin/env bash
# Checks rith's Verilog testbench (rith atpg --testbench) in Icarus Verilog:
#   1. ISCAS'89 circuits, mapped to tests/data/tiny.lib, scan inserted with one
#      and several chains: chain test + patterns must PASS on the netlist.
#   2. A design with an asynchronous reset (tests/data/dc_style.v): chain test,
#      reset test and patterns must PASS.
#   3. The testbench must catch real problems: a broken chain, a changed gate,
#      a reset that does not reset. Each must FAIL, in the right step.
#
# usage: tests/sim/check_testbench.sh RITH ISCAS89_BENCH_DIR [CIRCUIT:CHAINS ...]
# needs iverilog and vvp on PATH.
set -euo pipefail

rith=$(cd "$(dirname "$1")" && pwd)/$(basename "$1")
bench=$(cd "$2" && pwd)
shift 2
circuits=("$@")
[ ${#circuits[@]} -gt 0 ] || circuits=(s298:1 s298:3 s1423:1 s1423:4 s5378:1 s5378:4 s9234:8 s13207:16)
here=$(cd "$(dirname "$0")" && pwd)
lib=$here/../data/tiny.lib
cells=$here/tiny_cells.v
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
cd "$work"
failed=0

# A .bench circuit as a tiny.lib netlist: rith writes Verilog primitives and
# rith_dff flops; the flops become DFF_X1 so that 'rith scan' can replace them.
to_lib_netlist() {
  "$rith" convert "$bench/$1.bench" "$1_raw.v" >/dev/null
  sed -E 's/rith_dff (\S+) \(\.C\(([^)]*)\), \.D\(([^)]*)\), \.Q\(([^)]*)\)\);/DFF_X1 \1 (.CK(\2), .D(\3), .Q(\4));/' \
    "$1_raw.v" | sed '/^module rith_dff/,/^endmodule/d' >"$1.v"
}

# simulate NAME TB NETLIST CELLS -> NAME.log
simulate() {
  iverilog -o "$1.vvp" "$2" "$3" "$4"
  vvp -n "$1.vvp" >"$1.log"
}

expect_pass() {
  if grep -q '^PASS$' "$1.log"; then
    echo "ok    $1: $(grep '^rith testbench' "$1.log")"
  else
    echo "FAIL  $1 should pass:"; head -30 "$1.log"; failed=1
  fi
}

# expect_fail NAME PATTERN: FAIL, and the first mismatch matches PATTERN.
expect_fail() {
  if grep -q '^FAIL$' "$1.log" && grep -m1 '^MISMATCH' "$1.log" | grep -q "$2"; then
    echo "ok    $1 fails as it should: $(grep -m1 '^MISMATCH' "$1.log")"
  else
    echo "FAIL  $1 should fail with '$2':"; head -30 "$1.log"; failed=1
  fi
}

for cc in "${circuits[@]}"; do
  c=${cc%%:*} n=${cc##*:}
  [ -f "$c.v" ] || to_lib_netlist "$c"
  "$rith" scan "$c.v" --lib "$lib" --chains "$n" -o "${c}_c$n.v" >/dev/null
  "$rith" atpg "${c}_c$n.v" --lib "$lib" --stil "${c}_c$n.stil" --testbench "${c}_c${n}_tb.v" >/dev/null
  simulate "${c}_c$n" "${c}_c${n}_tb.v" "${c}_c$n.v" "$cells"
  expect_pass "${c}_c$n"
done

# Asynchronous reset: chain test, reset test, patterns.
"$rith" scan "$here/../data/dc_style.v" --lib "$lib" -o dc.v >/dev/null
"$rith" atpg dc.v --lib "$lib" --stil dc.stil --testbench dc_tb.v >/dev/null
grep -q 'step = "reset test"' dc_tb.v || { echo "FAIL  dc_tb.v has no reset test"; failed=1; }
simulate dc dc_tb.v dc.v "$cells"
expect_pass dc

# The testbench must fail on a netlist that is wrong.
c=${circuits[0]%%:*}
"$rith" scan "$c.v" --lib "$lib" --chains 2 -o good.v >/dev/null
"$rith" atpg good.v --lib "$lib" --stil good.stil --testbench good_tb.v >/dev/null
simulate good good_tb.v good.v "$cells"
expect_pass good
#   a scan cell whose SI is tied: the chain is broken there
inst=$(grep -m1 -oE 'SDFF_X1 \S+ +\(.*\.SI\(test_si1\)' good.v | awk '{print $2}')
sed -E "/ $inst /s/\.SI\(test_si1\)/.SI(1'b0)/" good.v >broken_chain.v
simulate broken_chain good_tb.v broken_chain.v "$cells"
expect_fail broken_chain "unloading chain test 1"
#   one gate changed: a pattern fails, not the chain test
sed -E '0,/^  nand /s//  and /' good.v >broken_gate.v
cmp -s good.v broken_gate.v && { echo "FAIL  no nand gate to change in good.v"; failed=1; }
simulate broken_gate good_tb.v broken_gate.v "$cells"
expect_fail broken_gate "pattern"
grep -q 'chain test: pass' broken_gate.log || { echo "FAIL  broken_gate: chain test should pass"; failed=1; }
#   a reset that does not reset: the reset test fails
sed 's/!RN ? 1.b0 : SE ? SI : D/SE ? SI : D/' "$cells" >no_reset_cells.v
cmp -s "$cells" no_reset_cells.v && { echo "FAIL  could not break SDFFR_X1"; failed=1; }
simulate no_reset dc_tb.v dc.v no_reset_cells.v
expect_fail no_reset "reset test"

[ $failed = 0 ] && echo "all testbench checks passed"
exit $failed
