#!/usr/bin/env bash
# Synthesizes an RTL design with Yosys into two flat structural netlists for
# tests/equiv/yosys_roundtrip.sh:
#   OUT/TOP_gen.v   Yosys generic cells ($_AND_, $_MUX_, $_DFF_P_, $_DFF_PN0_, ...)
#   OUT/TOP_lib.v   cells of tests/data/tiny.lib, with DFFR_X1 for flops that
#                   have an asynchronous reset
# Undefined bits (x) become 0: rith reads no x constants.
#
# usage: tests/equiv/synth_tiny.sh TOP OUT_DIR RTL_FILE... [-I INCLUDE_DIR]
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
lib=$here/../data/tiny.lib
top=$1 out=$2
shift 2
read="read_verilog -defer $*"
common="$read; hierarchy -top $top; synth -flatten -top $top; setundef -zero"
# A script file, not -p: newer Yosys (0.52) splits a -p string at commas.
cat >"$out/$top.synth.ys" <<EOF
  $common
  dfflegalize -cell \$_DFF_P_ 01 -cell \$_DFF_N_ 01 -cell \$_DFF_PN0_ 01 -cell \$_DFF_PN1_ 01 -cell \$_DFF_PP0_ 01 -cell \$_DFF_PP1_ 01
  opt_clean -purge; write_verilog -noattr -noexpr $out/${top}_gen.v
  design -reset
  $common; dfflegalize -cell \$_DFF_P_ 01 -cell \$_DFF_N_ 01 -cell \$_DFF_PN0_ 01
  dfflibmap -liberty $lib; abc -g NAND,XOR,MUX,AOI3,OAI3; techmap -map $here/tiny_map.v
  opt_clean -purge; write_verilog -noattr -noexpr $out/${top}_lib.v
EOF
yosys -q -l "$out/$top.synth.log" -s "$out/$top.synth.ys" >/dev/null 2>"$out/$top.synth.err" ||
  { grep -m3 ERROR "$out/$top.synth.err" >&2; exit 1; }
