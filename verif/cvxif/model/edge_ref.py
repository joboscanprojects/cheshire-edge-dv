# Copyright 2026 Joboscan Projects SL
# SPDX-License-Identifier: Apache-2.0
#
"""Modelo de referencia de las instrucciones del coprocesador edge_cvxif.

Misma aritmetica que rq() en eyenet.c / eyes_cls.c y requant_fixed() en golden_eyenet.py.
"""

MASK64 = (1 << 64) - 1
OPCODE_CUSTOM3 = 0x7B
FUNCT3 = 1
FUNCT7_DOT8 = 0x10
FUNCT7_REQUANT = 0x11


def s8(b):
    return b - 256 if b & 0x80 else b


def s32(x):
    x &= 0xFFFF_FFFF
    return x - (1 << 32) if x & 0x8000_0000 else x


def pack_u8(vals):
    return sum((v & 0xFF) << (8 * i) for i, v in enumerate(vals))


def dot8(rs1, rs2):
    """sum u8(rs1.b[i]) * s8(rs2.b[i]); devuelve el entero con signo."""
    return sum(((rs1 >> (8 * i)) & 0xFF) * s8((rs2 >> (8 * i)) & 0xFF) for i in range(8))


def requant_operands(m, sh):
    return (m & 0xFFFF) | ((sh & 0x3F) << 16)


def requant(rs1, rs2):
    acc = s32(rs1)
    m = rs2 & 0xFFFF
    sh = (rs2 >> 16) & 0x3F
    x = acc * m + ((1 << (sh - 1)) if sh else 0)
    y = x >> sh                      # >> de Python = desplazamiento aritmetico
    return 0 if y < 0 else min(y, 255)


def to_u64(v):
    return v & MASK64


def encode_r(funct7, rs2, rs1, rd, funct3=FUNCT3, opcode=OPCODE_CUSTOM3):
    return (funct7 << 25) | (rs2 << 20) | (rs1 << 15) | (funct3 << 12) | (rd << 7) | opcode
