# Copyright 2026 Joboscan Projects SL
# SPDX-License-Identifier: Apache-2.0
#
"""Modelo de referencia de edge_npu (P2): matriz 8x8 y recuantizacion.

Misma aritmetica que rq() de eyenet.c, requant_fixed() de golden_eyenet.py y edge_alu (P3).
"""
import numpy as np

N = 8


def s8(b):
    return b - 256 if b & 0x80 else b


def unpack_u8(word):
    return [(word >> (8 * i)) & 0xFF for i in range(N)]


def unpack_s8(word):
    return [s8((word >> (8 * i)) & 0xFF) for i in range(N)]


def pack_u8(vals):
    return sum((int(v) & 0xFF) << (8 * i) for i, v in enumerate(vals))


def wrap32(v):
    v &= 0xFFFF_FFFF
    return v - (1 << 32) if v & 0x8000_0000 else v


def tile(xs, ws):
    """acc[i][j] = sum_c s8(w_c.b[i]) * u8(x_c.b[j])  (lista de palabras de 64 bits)."""
    acc = np.zeros((N, N), dtype=np.int64)
    for x, w in zip(xs, ws):
        acc += np.outer(np.array(unpack_s8(w)), np.array(unpack_u8(x)))
    return acc


def requant(acc, bias, m, sh):
    s = wrap32(int(acc) + int(bias))
    x = s * m + ((1 << (sh - 1)) if sh else 0)
    y = x >> sh
    return 0 if y < 0 else min(y, 255)


def layer_1x1(x, w, b, m, sh, int32_out=False):
    """Capa 1x1 completa: x uint8 [C][P], w int8 [O][C] -> y uint8 [O][P] (o int32)."""
    acc = w.astype(np.int64) @ x.astype(np.int64) + b.astype(np.int64)[:, None]
    if int32_out:
        return acc.astype(np.int32)
    v = acc * m.astype(np.int64)[:, None]
    rnd = np.where(sh > 0, 1 << np.maximum(sh.astype(np.int64) - 1, 0), 0)[:, None]
    y = (v + rnd) >> sh.astype(np.int64)[:, None]
    return np.clip(y, 0, 255).astype(np.uint8)
