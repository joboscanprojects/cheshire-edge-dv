# Copyright 2026 Joboscan Projects SL
# SPDX-License-Identifier: Apache-2.0
#
"""cocotb: edge_npu completo (registros + DMA + matriz + recuantizacion) con memoria AXI.

1) Las 7 capas 1x1 reales de EyeNet con los 2 vectores golden (entrada, pesos, parametros y salida
   exacta generados por el C de referencia, bit a bit igual a golden_eyenet.py).
2) Capas aleatorias: C, O (no multiplo de 8), P, M, sh y modo int32, con contrapresion AXI.
3) Registros: VERSION, done W1C, interrupcion, CYCLES.
"""
import os
import random
import struct
import sys

import numpy as np
import cocotb
from cocotb.clock import Clock
from cocotb.triggers import FallingEdge, RisingEdge, ReadOnly
from cocotbext.axi import AxiBus, AxiRam

sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", "model"))
import npu_ref as ref  # noqa: E402

MEM = 1 << 20
XA, WA, PA, YA = 0x10000, 0x40000, 0x48000, 0x60000
NR = int(os.environ.get("N_RANDOM", "25"))


def pause(rng, p):
    while True:
        yield rng.random() < p


async def setup(dut, backpressure=0.0, seed=0):
    cocotb.start_soon(Clock(dut.clk_i, 10, units="ns").start())
    for s in ("reg_addr_i", "reg_write_i", "reg_wdata_i", "reg_wstrb_i", "reg_valid_i"):
        getattr(dut, s).value = 0
    dut.rst_ni.value = 0
    ram = AxiRam(AxiBus.from_prefix(dut, "m_axi"), dut.clk_i, dut.rst_ni, reset_active_level=False, size=MEM)
    if backpressure:
        rng = random.Random(seed)
        for ch in (ram.read_if.ar_channel, ram.read_if.r_channel, ram.write_if.aw_channel,
                   ram.write_if.w_channel, ram.write_if.b_channel):
            ch.set_pause_generator(pause(rng, backpressure))
    for _ in range(3):
        await RisingEdge(dut.clk_i)
    dut.rst_ni.value = 1
    await FallingEdge(dut.clk_i)
    return ram


async def wreg(dut, addr, val):
    dut.reg_addr_i.value = addr
    dut.reg_write_i.value = 1
    dut.reg_wdata_i.value = val & 0xFFFF_FFFF
    dut.reg_wstrb_i.value = 0xF
    dut.reg_valid_i.value = 1
    await FallingEdge(dut.clk_i)
    dut.reg_valid_i.value = 0
    dut.reg_write_i.value = 0


async def rreg(dut, addr):
    dut.reg_addr_i.value = addr
    dut.reg_write_i.value = 0
    dut.reg_valid_i.value = 1
    await ReadOnly()
    v = int(dut.reg_rdata_o.value)
    await FallingEdge(dut.clk_i)
    dut.reg_valid_i.value = 0
    return v


def put_layer(ram, x, w, b, m, sh):
    """Prepara la memoria como el driver: X [C][P], W traspuesta [C][O8], PR {sh, M, b} x O8."""
    C, P = x.shape
    O = w.shape[0]
    O8 = (O + 7) // 8 * 8
    wt = np.zeros((C, O8), dtype=np.int8)
    wt[:, :O] = w.T
    pr = b""
    for o in range(O8):
        bb, mm, ss = (int(b[o]), int(m[o]), int(sh[o])) if o < O else (0, 0, 0)
        pr += struct.pack("<Q", (bb & 0xFFFF_FFFF) | ((mm & 0xFFFF) << 32) | ((ss & 0x3F) << 48))
    ram.write(XA, x.astype(np.uint8).tobytes())
    ram.write(WA, wt.tobytes())
    ram.write(PA, pr)


async def run_layer(dut, ram, C, O, P, int32, timeout=400000):
    await wreg(dut, 0x08, XA)
    await wreg(dut, 0x0C, WA)
    await wreg(dut, 0x10, PA)
    await wreg(dut, 0x14, YA)
    await wreg(dut, 0x18, C | (O << 8))
    await wreg(dut, 0x1C, P)
    await wreg(dut, 0x20, int(int32))
    await wreg(dut, 0x00, 1)
    for _ in range(timeout):
        st = await rreg(dut, 0x04)
        if not st & 1:
            break
    else:
        raise AssertionError("el acelerador no termina")
    assert st & 2, "done no activo al terminar"
    assert not st & 4, "error AXI"
    cyc = await rreg(dut, 0x24)
    n = O * P * (4 if int32 else 1)
    y = ram.read(YA, n)
    return (np.frombuffer(y, dtype=np.int32 if int32 else np.uint8).reshape(O, P), cyc)


def load_vectors():
    path = os.path.join(os.path.dirname(__file__), "vectors", "eyenet_pw.bin")
    d = open(path, "rb").read()
    k, out = 0, []
    while k < len(d):
        g, i, C, O, P, i32 = struct.unpack_from("<6i", d, k); k += 24
        x = np.frombuffer(d, np.uint8, C * P, k).reshape(C, P); k += C * P
        w = np.frombuffer(d, np.int8, O * C, k).reshape(O, C); k += O * C
        b = np.frombuffer(d, np.int32, O, k); k += 4 * O
        m = np.frombuffer(d, np.int32, O, k); k += 4 * O
        sh = np.frombuffer(d, np.uint8, O, k); k += O
        ny = O * P * (4 if i32 else 1)
        y = np.frombuffer(d, np.int32 if i32 else np.uint8, O * P, k).reshape(O, P); k += ny
        out.append((g, i, C, O, P, i32, x, w, b, m, sh, y))
    return out


@cocotb.test()
async def eyenet_capas_1x1_reales(dut):
    ram = await setup(dut)
    total = 0
    for g, i, C, O, P, i32, x, w, b, m, sh, y in load_vectors():
        put_layer(ram, x, w, b, m, sh)
        got, cyc = await run_layer(dut, ram, C, O, P, i32)
        assert np.array_equal(got, y), f"golden {g}, capa {i} ({C}->{O}, P={P}): distinta"
        total += cyc
        dut._log.info(f"golden {g} capa {i:2d} {C:2d}->{O:2d} P={P:3d}: bit a bit OK, {cyc} ciclos")
    dut._log.info(f"capas 1x1 de EyeNet (por inferencia): {total // 2} ciclos")


async def random_layers(dut, ram, rng, n):
    for k in range(n):
        while True:
            C = rng.choice([1, 2, 3, 8, 16, 32, 64, rng.randint(1, 64)])
            O = rng.choice([3, 8, 16, 32, 64, rng.randint(1, 64)])
            P = 8 * rng.randint(1, 72)
            O8 = (O + 7) // 8 * 8
            i32 = rng.random() < 0.2
            if C * P // 8 <= 4096 and C * O8 // 8 <= 512 and O * P * (4 if i32 else 1) // 8 <= 4096:
                break
        x = np.array([[rng.randint(0, 255) for _ in range(P)] for _ in range(C)], dtype=np.uint8)
        w = np.array([[rng.randint(-128, 127) for _ in range(C)] for _ in range(O)], dtype=np.int8)
        b = np.array([rng.randint(-20000, 20000) for _ in range(O)], dtype=np.int32)
        m = np.array([rng.randint(1 << 14, 1 << 15) for _ in range(O)], dtype=np.int32)
        sh = np.array([rng.randint(14, 24) for _ in range(O)], dtype=np.uint8)
        put_layer(ram, x, w, b, m, sh)
        got, cyc = await run_layer(dut, ram, C, O, P, i32)
        exp = ref.layer_1x1(x, w, b, m, sh, int32_out=i32)
        assert np.array_equal(got, exp), f"capa aleatoria {k}: C={C} O={O} P={P} int32={i32} distinta"
    dut._log.info(f"{n} capas aleatorias OK")


@cocotb.test()
async def capas_aleatorias(dut):
    ram = await setup(dut)
    await random_layers(dut, ram, random.Random(1), NR)


@cocotb.test()
async def capas_aleatorias_con_contrapresion(dut):
    ram = await setup(dut, backpressure=0.3, seed=2)
    await random_layers(dut, ram, random.Random(3), NR)


@cocotb.test()
async def registros(dut):
    ram = await setup(dut)
    assert await rreg(dut, 0x28) == 0x4E50_0001
    rng = np.random.default_rng(4)
    x = rng.integers(0, 256, (8, 16), dtype=np.uint8)
    w = rng.integers(-128, 128, (8, 8), dtype=np.int8)
    put_layer(ram, x, w, np.zeros(8, np.int32), np.full(8, 1 << 14), np.full(8, 18, np.uint8))
    await wreg(dut, 0x00, 2)                                   # irq_en sin arrancar
    assert int(dut.irq_o.value) == 0
    await run_layer(dut, ram, 8, 8, 16, False)                 # (arranca con CTRL = 1: irq_en se borra)
    await wreg(dut, 0x00, 2)
    assert int(dut.irq_o.value) == 1, "irq con done e irq_en"
    await wreg(dut, 0x04, 2)                                   # done W1C
    assert (await rreg(dut, 0x04)) & 2 == 0 and int(dut.irq_o.value) == 0
    dut._log.info("registros OK")
