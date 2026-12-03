// SPDX-License-Identifier: Apache-2.0
// Yosys techmap from the gates of 'abc -g NAND,XOR,MUX,AOI3,OAI3' onto the
// combinational cells of tests/data/tiny.lib (which has no timing tables, so
// 'abc -liberty' cannot use it). Used by tests/equiv/synth_tiny.sh.
module \$_NOT_ (input A, output Y);  INV_X1 _TECHMAP_REPLACE_ (.A(A), .ZN(Y)); endmodule
module \$_BUF_ (input A, output Y);  BUF_X1 _TECHMAP_REPLACE_ (.A(A), .Z(Y)); endmodule
module \$_NAND_ (input A, B, output Y);  NAND2_X1 _TECHMAP_REPLACE_ (.A1(A), .A2(B), .ZN(Y)); endmodule
module \$_XOR_ (input A, B, output Y);  XOR2_X1 _TECHMAP_REPLACE_ (.A(A), .B(B), .Z(Y)); endmodule
module \$_MUX_ (input A, B, S, output Y);  MUX2_X1 _TECHMAP_REPLACE_ (.A(A), .B(B), .S(S), .Z(Y)); endmodule
// Y = ~((A & B) | C)
module \$_AOI3_ (input A, B, C, output Y);  AOI21_X1 _TECHMAP_REPLACE_ (.A(C), .B1(A), .B2(B), .ZN(Y)); endmodule
// Y = ~((A | B) & C)
module \$_OAI3_ (input A, B, C, output Y);  OAI21_X1 _TECHMAP_REPLACE_ (.A(C), .B1(A), .B2(B), .ZN(Y)); endmodule
