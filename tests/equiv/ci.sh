#!/usr/bin/env bash
# The CI job 'yosys-roundtrip': downloads public benchmarks, synthesizes some
# OpenCores designs with Yosys, and proves rith's read/write round trip on all
# of them with tests/equiv/yosys_roundtrip.sh.
#
# usage: tests/equiv/ci.sh RITH WORK_DIR
# needs yosys, python3 and curl on PATH.
set -euo pipefail
rith=$(cd "$(dirname "$1")" && pwd)/$(basename "$1")
mkdir -p "$2"
work=$(cd "$2" && pwd)
here=$(cd "$(dirname "$0")" && pwd)
raw=https://raw.githubusercontent.com/ispras/hdl-benchmarks/master

fetch() { curl -fsSL --retry 4 -o "$2" "$1"; }

# .bench circuits: ISCAS'85 and ISCAS'89 from ispras/hdl-benchmarks.
iscas85="c17 c432 c499 c880 c1355 c1908 c2670 c3540 c5315 c6288 c7552"
iscas89="s27 s208 s298 s344 s349 s382 s386 s420 s444 s510 s526 s641 s713 s820 s832 s838 s953 s1196 s1238 s1423 s1488 s1494 s5378 s9234 s13207 s15850"
mkdir -p "$work/bench"
for c in $iscas85; do [ -f "$work/bench/$c.bench" ] || fetch "$raw/iscas85/bench/$c.bench" "$work/bench/$c.bench"; done
for c in $iscas89; do [ -f "$work/bench/$c.bench" ] || fetch "$raw/iscas89/bench/$c.bench" "$work/bench/$c.bench"; done

# OpenCores RTL (IWLS'05), synthesized by Yosys to generic cells and to
# tests/data/tiny.lib: DIR:TOP
designs="i2c:i2c_master_top simple_spi:simple_spi_top sasc:sasc_top ss_pcm:pcm_slv_top usb_phy:usb_phy spi:spi_top"
mkdir -p "$work/net"
for dt in $designs; do
  d=${dt%%:*} top=${dt##*:} src=$work/rtl/$d
  if [ ! -f "$work/net/${top}_lib.v" ]; then
    mkdir -p "$src"
    fetch "$raw/iwls05/opencores/rtl/$d/$top.files" "$src/$top.files"
    files=()
    while read -r f; do
      f=${f%$'\r'}
      [ -n "$f" ] || continue
      fetch "$raw/iwls05/opencores/rtl/$d/$f" "$src/$f"
      files+=("$src/$f")
    done <"$src/$top.files"
    "$here/synth_tiny.sh" "$top" "$work/net" -I"$src" "${files[@]}"
  fi
done

failed=0
"$here/yosys_roundtrip.sh" "$rith" "$work"/bench/*.bench "$work"/net/*_gen.v || failed=1
"$here/yosys_roundtrip.sh" "$rith" --lib "$here/../data/tiny.lib" "$work"/net/*_lib.v \
  "$here"/../data/{dc_style,scan_domains,primitives,yosys_small}.v || failed=1
exit $failed
