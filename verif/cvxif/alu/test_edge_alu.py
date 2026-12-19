# Copyright 2026 Joboscan Projects SL
# SPDX-License-Identifier: Apache-2.0
#
"""cocotb: edge_alu contra el modelo de referencia (dot8 / requant)."""
import os
import random
import sys

import cocotb
from cocotb.clock import Clock
from cocotb.triggers import FallingEdge, RisingEdge

sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", "model"))
import edge_ref as ref  # noqa: E402

DOT8, REQUANT = 1, 2
N = int(os.environ.get("N_RANDOM", "20000"))
MAX_LAT = 8      # ciclos maximos que esperamos a que salga el ultimo resultado


async def reset(dut):
    cocotb.start_soon(Clock(dut.clk_i, 10, units="ns").start())
    dut.rst_ni.value = 0
    dut.fire_i.value = 0
    dut.opcode_i.value = 0
    dut.rs1_i.value = 0
    dut.rs2_i.value = 0
    dut.id_i.value = 0
    dut.rd_i.value = 0
    for _ in range(3):
        await RisingEdge(dut.clk_i)
    dut.rst_ni.value = 1
    await RisingEdge(dut.clk_i)


class Monitor:
    """Recoge (result, id, rd) en cada flanco de bajada con valid_o = 1."""

    def __init__(self, dut):
        self.dut, self.out = dut, []
        cocotb.start_soon(self._run())

    async def _run(self):
        d = self.dut
        while True:
            await FallingEdge(d.clk_i)
            if int(d.valid_o.value):
                assert int(d.we_o.value) == 1
                self.out.append((int(d.result_o.value), int(d.id_o.value), int(d.rd_o.value)))


async def run_vectors(dut, vectors, gaps=0.0, seed=0):
    """Aplica un vector por ciclo (o con huecos) y compara las salidas en orden con el modelo,
    sea cual sea la latencia de la ALU."""
    rng = random.Random(seed)
    mon = Monitor(dut)
    await FallingEdge(dut.clk_i)
    for op, a, b, tag in vectors:
        while rng.random() < gaps:
            dut.fire_i.value = 0
            await FallingEdge(dut.clk_i)
        dut.fire_i.value = 1
        dut.opcode_i.value = op
        dut.rs1_i.value = a
        dut.rs2_i.value = b
        dut.id_i.value = tag & 7
        dut.rd_i.value = (tag % 31) + 1
        await FallingEdge(dut.clk_i)
    dut.fire_i.value = 0
    for _ in range(MAX_LAT + 2):
        await FallingEdge(dut.clk_i)
    assert len(mon.out) == len(vectors), f"{len(mon.out)} resultados para {len(vectors)} vectores"
    errors = 0
    for (op, a, b, tag), got in zip(vectors, mon.out):
        exp = (ref.to_u64(ref.dot8(a, b) if op == DOT8 else ref.requant(a, b)), tag & 7, (tag % 31) + 1)
        if got != exp:
            errors += 1
            if errors <= 5:
                dut._log.error(f"op={op} rs1={a:#018x} rs2={b:#018x} -> {got}, esperado {exp}")
    assert errors == 0, f"{errors} errores de {len(vectors)}"
    dut._log.info(f"{len(vectors)} vectores OK")


def rnd64(rng):
    return rng.getrandbits(64)


@cocotb.test()
async def dot8_esquinas(dut):
    await reset(dut)
    u = [0, 1, 127, 128, 255]
    s = [0, 1, 127, 0x80, 0xFF]   # 0, 1, 127, -128, -1
    vecs = []
    for a in u:
        for w in s:
            vecs.append((DOT8, ref.pack_u8([a] * 8), ref.pack_u8([w] * 8), len(vecs)))
    # extremos de la suma: 8*255*127 y 8*255*(-128)
    vecs.append((DOT8, ref.pack_u8([255] * 8), ref.pack_u8([127] * 8), 1))
    vecs.append((DOT8, ref.pack_u8([255] * 8), ref.pack_u8([0x80] * 8), 2))
    await run_vectors(dut, vecs)


@cocotb.test()
async def dot8_aleatorio(dut):
    await reset(dut)
    rng = random.Random(1)
    await run_vectors(dut, [(DOT8, rnd64(rng), rnd64(rng), i) for i in range(N)])


@cocotb.test()
async def mezcla_con_huecos(dut):
    """dot8 y requant mezclados, con ciclos sin emision entre medias (pipeline parcial)."""
    await reset(dut)
    rng = random.Random(4)
    vecs = []
    for i in range(N // 4):
        if rng.random() < 0.5:
            vecs.append((DOT8, rnd64(rng), rnd64(rng), i))
        else:
            vecs.append((REQUANT, rnd64(rng), ref.requant_operands(rng.randint(1 << 14, 1 << 15),
                                                                   rng.randint(18, 27)), i))
    await run_vectors(dut, vecs, gaps=0.4, seed=5)


@cocotb.test()
async def requant_rango_red(dut):
    """M y sh en el rango real de EyeNet / clasificador: M en [2^14, 2^15], sh en [18, 27]."""
    await reset(dut)
    rng = random.Random(2)
    vecs = []
    for i in range(N):
        acc = rng.randint(-(1 << 20), 1 << 22)
        m = rng.randint(1 << 14, 1 << 15)
        sh = rng.randint(18, 27)
        hi = rng.getrandbits(32) << 32          # bits altos de rs1 deben ignorarse
        vecs.append((REQUANT, hi | (acc & 0xFFFF_FFFF), ref.requant_operands(m, sh), i))
    await run_vectors(dut, vecs)


@cocotb.test()
async def requant_aleatorio_y_bordes(dut):
    await reset(dut)
    rng = random.Random(3)
    vecs = []
    for acc in [0, 1, -1, 0x7FFF_FFFF, -0x8000_0000]:
        for m in [0, 1, 0x8000, 0xFFFF]:
            for sh in [0, 1, 15, 31, 47, 63]:
                vecs.append((REQUANT, acc & 0xFFFF_FFFF, ref.requant_operands(m, sh), len(vecs)))
    # bordes del redondeo: y = 254.5, 255.5, -0.5 en punto fijo
    for sh in [18, 24]:
        for k in [254, 255, -1, 0]:
            x = (2 * k + 1) << (sh - 1)          # (k + 0.5) * 2^sh
            vecs.append((REQUANT, x & 0xFFFF_FFFF, ref.requant_operands(1, sh), len(vecs)))
    vecs += [(REQUANT, rnd64(rng), rnd64(rng), i) for i in range(N)]
    await run_vectors(dut, vecs)


@cocotb.test()
async def sin_fire_no_hay_resultado(dut):
    await reset(dut)
    dut.opcode_i.value = DOT8
    for _ in range(10):
        await FallingEdge(dut.clk_i)
        assert int(dut.valid_o.value) == 0
