// cheshire-edge-dv · P3 · Coprocesador CV-X-IF para INT8 (edge_cvxif)
//
// Tabla de instrucciones del coprocesador. Mismo formato que cvxif_instr_pkg del CVA6,
// para poder reutilizar sus decodificadores (instr_decoder, compressed_instr_decoder).
//
// Codificacion: tipo R, opcode custom-3 (0x7B), funct3 = 1
//   funct7 = 0x10  dot8    rd, rs1, rs2   rd = sum_{i=0..7} u8(rs1.b[i]) * s8(rs2.b[i])   (64 bits con signo)
//   funct7 = 0x11  requant rd, rs1, rs2   acc = s32(rs1[31:0]), M = u16(rs2[15:0]), sh = rs2[21:16]
//                                          rd = clamp((acc*M + 2^(sh-1)) >>> sh, 0, 255)  (sh = 0: sin redondeo)
// Cualquier otra instruccion se rechaza (accept = 0) y el CVA6 la trata como ilegal.
//
// SPDX-License-Identifier: Apache-2.0 WITH SHL-2.0

package edge_cvxif_pkg;

  typedef enum logic [3:0] {
    ILLEGAL = 4'h0,
    DOT8    = 4'h1,
    REQUANT = 4'h2
  } opcode_t;

  // ---- formato identico a cvxif_instr_pkg (lo exige instr_decoder) ----
  typedef struct packed {
    logic       accept;
    logic       writeback;
    logic [2:0] register_read;  // {rs3, rs2, rs1}
  } issue_resp_t;

  typedef struct packed {
    logic        accept;
    logic [31:0] instr;
  } compressed_resp_t;

  typedef struct packed {
    logic [31:0] instr;
    logic [31:0] mask;
    issue_resp_t resp;
    opcode_t     opcode;
  } copro_issue_resp_t;

  typedef struct packed {
    logic [15:0]      instr;
    logic [15:0]      mask;
    compressed_resp_t resp;
  } copro_compressed_resp_t;

  //                       funct7    rs2   rs1  f3   rd    opcode
  localparam logic [31:0] MASK_R = 32'b1111111_00000_00000_111_00000_1111111;

  parameter int unsigned NbInstr = 2;
  parameter copro_issue_resp_t CoproInstr[NbInstr] = '{
      '{
          // dot8 rd, rs1, rs2
          instr : 32'b0010000_00000_00000_001_00000_1111011,
          mask  : MASK_R,
          resp  : '{accept : 1'b1, writeback : 1'b1, register_read : 3'b011},
          opcode: DOT8
      },
      '{
          // requant rd, rs1, rs2
          instr : 32'b0010001_00000_00000_001_00000_1111011,
          mask  : MASK_R,
          resp  : '{accept : 1'b1, writeback : 1'b1, register_read : 3'b011},
          opcode: REQUANT
      }
  };

  // No aceptamos instrucciones comprimidas: una entrada que nunca acepta
  // (el decodificador necesita NbInstr >= 1).
  parameter int unsigned NbCompInstr = 1;
  parameter copro_compressed_resp_t CoproCompInstr[NbCompInstr] = '{
      '{instr : 16'h0000, mask : 16'hFFFF, resp : '{accept : 1'b0, instr : 32'h0}}
  };

endpackage
