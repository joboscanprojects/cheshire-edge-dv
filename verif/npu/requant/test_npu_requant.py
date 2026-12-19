# Copyright 2026 Joboscan Projects SL
# SPDX-License-Identifier: Apache-2.0
#
"""cocotb: npu_requant (8 carriles, 2 etapas) contra el modelo de referencia."""
import os
import random
import sys

import cocotb
from cocotb.clock import Clock
from cocotb.triggers import FallingEdge, RisingEdge

sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", "model"))
import npu_ref as ref  # noqa: E402

N = ref.N
NV = int(os.environ.get("N_RANDOM", "5000"))
LAT = 2


async def reset(dut):
    cocotb.start_soon(Clock(dut.clk_i, 10, units="ns").start())
    for s in ("valid_i", "acc_i", "bias_i", "m_i", "sh_i"):
        getattr(dut, s).value = 0
    dut.rst_ni.value = 0
    for _ in range(3):
        await RisingEdge(dut.clk_i)
    dut.rst_ni.value = 1
    await FallingEdge(dut.clk_i)


def pack_acc(acc):
    return sum((a & 0xFFFF_FFFF) << (32 * j) for j, a in enumerate(acc))


async def run(dut, vecs, gaps=0.0, seed=0):
    """Una fila por ciclo (o con huecos); las salidas se recogen y comparan en orden."""
    rng = random.Random(seed)
    out = []

    async def mon():
        while True:
            await FallingEdge(dut.clk_i)
            if int(dut.valid_o.value):
                y = int(dut.y_o.value)
                s = int(dut.sum_o.value)
                out.append(([(y >> (8 * j)) & 0xFF for j in range(N)],
                            [ref.wrap32(s >> (32 * j)) for j in range(N)]))
    m = cocotb.start_soon(mon())
    for acc, b, mm, sh in vecs:
        while rng.random() < gaps:
            dut.valid_i.value = 0
            await FallingEdge(dut.clk_i)
        dut.valid_i.value = 1
        dut.acc_i.value = pack_acc(acc)
        dut.bias_i.value = b & 0xFFFF_FFFF
        dut.m_i.value = mm
        dut.sh_i.value = sh
        await FallingEdge(dut.clk_i)
    dut.valid_i.value = 0
    for _ in range(LAT + 2):
        await FallingEdge(dut.clk_i)
    m.kill()
    assert len(out) == len(vecs), f"{len(out)} salidas para {len(vecs)} filas"
    errors = 0
    for (acc, b, mm, sh), (y, s) in zip(vecs, out):
        ey = [ref.requant(a, b, mm, sh) for a in acc]
        es = [ref.wrap32(a + b) for a in acc]
        if y != ey or s != es:
            errors += 1
            if errors <= 3:
                dut._log.error(f"acc={acc[:2]} b={b} M={mm} sh={sh}: y={y[:2]} esp {ey[:2]}")
    assert errors == 0, f"{errors} filas distintas de {len(vecs)}"
    dut._log.info(f"{len(vecs)} filas OK")


@cocotb.test()
async def rango_red(dut):
    """Acumuladores y parametros en el rango de EyeNet: M en [2^14, 2^15], sh en [18, 27]."""
    await reset(dut)
    rng = random.Random(1)
    vecs = [([rng.randint(-(1 << 21), 1 << 21) for _ in range(N)], rng.randint(-(1 << 16), 1 << 16),
             rng.randint(1 << 14, 1 << 15), rng.randint(18, 27)) for _ in range(NV)]
    await run(dut, vecs)


@cocotb.test()
async def bordes_y_aleatorio(dut):
    await reset(dut)
    rng = random.Random(2)
    vecs = []
    for a in (0, 1, -1, 0x7FFF_FFFF, -0x8000_0000):
        for mm in (0, 1, 0x8000, 0xFFFF):
            for sh in (0, 1, 15, 31, 47, 63):
                vecs.append(([a] * N, 0, mm, sh))
    for sh in (18, 24):                  # bordes del redondeo: 254.5, 255.5, -0.5, 0.5
        for k in (254, 255, -1, 0):
            vecs.append(([(2 * k + 1) << (sh - 1)] * N, 0, 1, sh))
    vecs += [([ref.wrap32(rng.getrandbits(32)) for _ in range(N)], ref.wrap32(rng.getrandbits(32)),
              rng.getrandbits(16), rng.getrandbits(6)) for _ in range(NV)]
    await run(dut, vecs, gaps=0.3, seed=3)
