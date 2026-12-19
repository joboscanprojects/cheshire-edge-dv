# Copyright 2026 Joboscan Projects SL
# SPDX-License-Identifier: Apache-2.0
#
"""cocotb: npu_array (8x8, producto exterior, dos bancos) contra NumPy."""
import os
import random
import sys

import cocotb
from cocotb.clock import Clock
from cocotb.triggers import FallingEdge, RisingEdge, Timer

sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", "model"))
import npu_ref as ref  # noqa: E402

N = ref.N
NT = int(os.environ.get("N_TILES", "300"))


async def reset(dut):
    cocotb.start_soon(Clock(dut.clk_i, 10, units="ns").start())
    for s in ("en_i", "first_i", "x_i", "w_i", "snap_i", "rd_row_i"):
        getattr(dut, s).value = 0
    dut.rst_ni.value = 0
    for _ in range(3):
        await RisingEdge(dut.clk_i)
    dut.rst_ni.value = 1
    await FallingEdge(dut.clk_i)


async def read_bank(dut):
    """Lee las 8 filas del banco de lectura (combinacional)."""
    acc = [[0] * N for _ in range(N)]
    for i in range(N):
        dut.rd_row_i.value = i
        await Timer(100, units="ps")   # las 8 lecturas caben en medio ciclo (antes del flanco)
        v = int(dut.row_o.value)
        for j in range(N):
            acc[i][j] = ref.wrap32(v >> (32 * j))
    return acc


async def run_tiles(dut, tiles, snap_same_cycle, gap):
    """Bloques seguidos; el banco de cada bloque se lee mientras se calcula el siguiente."""
    errors = 0
    pending = None
    for xs, ws in tiles:
        for c, (x, w) in enumerate(zip(xs, ws)):
            dut.en_i.value = 1
            dut.first_i.value = int(c == 0)
            dut.x_i.value = x
            dut.w_i.value = w
            dut.snap_i.value = int(snap_same_cycle and c == len(xs) - 1)
            if c == 1 and pending is not None:            # leer el bloque anterior en paralelo
                got = await read_bank(dut)
                exp = ref.tile(*pending)
                if any(got[i][j] != exp[i][j] for i in range(N) for j in range(N)):
                    errors += 1
                    if errors <= 2:
                        dut._log.error(f"C={len(pending[0])} fila0 got={got[0][:3]} exp={list(exp[0][:3])}")
                pending = None
            await FallingEdge(dut.clk_i)
        dut.en_i.value = 0
        if not snap_same_cycle:
            dut.snap_i.value = 1
            await FallingEdge(dut.clk_i)
        dut.snap_i.value = 0
        if len(xs) == 1:
            # bloque de un solo beat: el anterior (si lo habia) ya no se puede leer, porque la
            # copia de este lo ha sustituido; se comprueba este directamente
            pending = None
            got = await read_bank(dut)
            if got != [list(r) for r in ref.tile(xs, ws)]:
                errors += 1
        else:
            pending = (xs, ws)
        for _ in range(gap):
            await FallingEdge(dut.clk_i)
    if pending is not None:
        got = await read_bank(dut)
        if got != [list(r) for r in ref.tile(*pending)]:
            errors += 1
    assert errors == 0, f"{errors} bloques distintos de {len(tiles)}"
    dut._log.info(f"{len(tiles)} bloques OK")


def rnd_tiles(rng, n, cmax=64):
    out = []
    for _ in range(n):
        c = rng.randint(1, cmax)
        out.append(([rng.getrandbits(64) for _ in range(c)], [rng.getrandbits(64) for _ in range(c)]))
    return out


@cocotb.test()
async def extremos(dut):
    """Maximos y minimos: 64 x 255 x (-128) y 64 x 255 x 127 caben en 32 bits."""
    await reset(dut)
    t = [([ref.pack_u8([255] * N)] * 64, [ref.pack_u8([0x80] * N)] * 64),
         ([ref.pack_u8([255] * N)] * 64, [ref.pack_u8([0x7F] * N)] * 64),
         ([ref.pack_u8(range(N))] * 3, [ref.pack_u8([1, 0xFF, 2, 0xFE, 3, 0xFD, 4, 0xFC])] * 3)]
    await run_tiles(dut, t, snap_same_cycle=True, gap=1)


@cocotb.test()
async def aleatorio_copia_mismo_ciclo(dut):
    await reset(dut)
    await run_tiles(dut, rnd_tiles(random.Random(1), NT), snap_same_cycle=True, gap=0)


@cocotb.test()
async def aleatorio_copia_ciclo_siguiente(dut):
    await reset(dut)
    await run_tiles(dut, rnd_tiles(random.Random(2), NT), snap_same_cycle=False, gap=2)
