#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Independent .bench -> behavioural Verilog translator, used as the "gold"
side of the Yosys round-trip check (tests/equiv/yosys_roundtrip.sh).

It shares no code with rith: every gate becomes an assign with a Verilog
operator, every DFF a reg clocked by rith_clk (the clock port rith adds to
.bench circuits). Net names are kept, so Yosys can match the flops by name.
"""
import re
import sys

OPS = {"AND": "&", "NAND": "&", "OR": "|", "NOR": "|", "XOR": "^", "XNOR": "^"}


def ident(n):
    return n if re.fullmatch(r"[A-Za-z_][A-Za-z0-9_$]*", n) else "\\" + n + " "


def main(src, dst, top):
    inputs, outputs, gates = [], [], []
    for raw in open(src):
        line = raw.split("#", 1)[0].strip()
        if not line:
            continue
        m = re.fullmatch(r"(INPUT|OUTPUT)\s*\(\s*(\S+?)\s*\)", line, re.I)
        if m:
            (inputs if m.group(1).upper() == "INPUT" else outputs).append(m.group(2))
            continue
        m = re.fullmatch(r"(\S+)\s*=\s*(\w+)\s*\((.*)\)", line)
        if not m:
            sys.exit(f"{src}: cannot parse: {line}")
        args = [a.strip() for a in m.group(3).split(",") if a.strip()]
        gates.append((m.group(1), m.group(2).upper(), args))

    # An output that is also an input becomes the port "<name>_out" (Verilog
    # has no port in both directions), the name rith's writer gives it.
    names = set(inputs) | {g[0] for g in gates} | set(outputs)
    port_of = {}
    for o in dict.fromkeys(outputs):
        p = o
        if o in inputs:
            p = o + "_out"
            while p in names:
                p += "_"
            names.add(p)
            gates.append((p, "BUFF", [o]))
        port_of[o] = p
    outputs = [port_of[o] for o in outputs]

    has_dff = any(t == "DFF" for _, t, _ in gates)
    out = open(dst, "w")
    ports = (["rith_clk"] if has_dff else []) + inputs + list(dict.fromkeys(outputs))
    out.write(f"module {ident(top)} (" + ", ".join(ident(p) for p in ports) + ");\n")
    if has_dff:
        out.write("  input rith_clk;\n")
    for i in inputs:
        out.write(f"  input {ident(i)};\n")
    outset = set(outputs)
    for o in dict.fromkeys(outputs):
        out.write(f"  output {ident(o)};\n")
    for lhs, t, _ in gates:
        kind = "reg" if t == "DFF" else "wire"
        if lhs in outset:
            out.write(f"  {kind} {ident(lhs)};\n" if kind == "reg" else "")
        else:
            out.write(f"  {kind} {ident(lhs)};\n")
    for lhs, t, args in gates:
        a = [ident(x) for x in args]
        if t == "DFF":
            out.write(f"  always @(posedge rith_clk) {ident(lhs)} <= {a[0]};\n")
        elif t in ("BUF", "BUFF"):
            out.write(f"  assign {ident(lhs)} = {a[0]};\n")
        elif t == "NOT":
            out.write(f"  assign {ident(lhs)} = ~{a[0]};\n")
        elif t in OPS:
            e = f" {OPS[t]} ".join(a)
            inv = t in ("NAND", "NOR", "XNOR")
            out.write(f"  assign {ident(lhs)} = {'~' if inv else ''}({e});\n")
        else:
            sys.exit(f"{src}: gate type {t} not handled")
    out.write("endmodule\n")


if __name__ == "__main__":
    if len(sys.argv) != 4:
        sys.exit("usage: bench2v.py in.bench out.v top")
    main(*sys.argv[1:])
