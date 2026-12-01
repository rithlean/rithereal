// Verilog models of the cells in tests/data/tiny.lib, for simulating netlists
// mapped to it (the testbench check in tests/sim/check_testbench.sh).
`timescale 1ns/1ps
module INV_X1 (input A, output ZN); assign ZN = ~A; endmodule
module BUF_X1 (input A, output Z); assign Z = A; endmodule
module NAND2_X1 (input A1, input A2, output ZN); assign ZN = ~(A1 & A2); endmodule
module AND3_X1 (input A1, input A2, input A3, output ZN); assign ZN = A1 & A2 & A3; endmodule
module AOI21_X1 (input A, input B1, input B2, output ZN); assign ZN = ~(A | (B1 & B2)); endmodule
module OAI21_X1 (input A, input B1, input B2, output ZN); assign ZN = ~(A & (B1 | B2)); endmodule
module XOR2_X1 (input A, input B, output Z); assign Z = A ^ B; endmodule
module MUX2_X1 (input A, input B, input S, output Z); assign Z = S ? B : A; endmodule
module HA_X1 (input A, input B, output CO, output S); assign CO = A & B; assign S = A ^ B; endmodule
module TIEHI_X1 (output Z); assign Z = 1'b1; endmodule
module FILLCELL_X1 (); endmodule
module DFF_X1 (input D, input CK, output reg Q, output QN);
  assign QN = ~Q;
  always @(posedge CK) Q <= D;
endmodule
module DFFR_X1 (input D, input RN, input CK, output reg Q, output QN);
  assign QN = ~Q;
  always @(posedge CK or negedge RN) Q <= !RN ? 1'b0 : D;
endmodule
module SDFF_X1 (input D, input SE, input SI, input CK, output reg Q, output QN);
  assign QN = ~Q;
  always @(posedge CK) Q <= SE ? SI : D;
endmodule
module SDFFR_X1 (input D, input RN, input SE, input SI, input CK, output reg Q);
  always @(posedge CK or negedge RN) Q <= !RN ? 1'b0 : SE ? SI : D;
endmodule
module DFFN_X1 (input D, input CKN, output reg Q);
  always @(negedge CKN) Q <= D;
endmodule
module SDFFN_X1 (input D, input SI, input SEN, input CKN, output reg Q);
  always @(negedge CKN) Q <= SEN ? D : SI;
endmodule
module DFFQN_X1 (input D, input CK, output QN);
  reg Q;
  assign QN = ~Q;
  always @(posedge CK) Q <= D;
endmodule
module SDFFQN_X1 (input D, input SE, input SI, input CK, output QN);
  reg Q;
  assign QN = ~Q;
  always @(posedge CK) Q <= SE ? SI : D;
endmodule
module DFFE_X1 (input D, input E, input CK, output reg Q);
  always @(posedge CK) if (E) Q <= D;
endmodule
module DLH_X1 (input D, input G, output reg Q);
  always @(*) if (G) Q = D;
endmodule
