# Copyright 2026 Joboscan Projects SL
# SPDX-License-Identifier: Apache-2.0
#
"""cocotb: npu_dma (AXI4 2D) contra una memoria AXI de cocotbext-axi.

Ida y vuelta: memoria (2D) -> buffer local -> memoria (otra forma 2D) y comparacion byte a byte.
Comprueba ademas las reglas AXI que importan aqui: rafagas <= 256 beats que no cruzan 4 KB,
wlast en el ultimo beat de cada rafaga, y lectura y escritura a la vez.
"""
import itertools
import random

import cocotb
from cocotb.clock import Clock
from cocotb.triggers import FallingEdge, RisingEdge, ReadOnly
from cocotbext.axi import AxiBus, AxiRam

MEM = 1 << 20
NJ = int(__import__("os").environ.get("N_JOBS", "40"))


def pause(rng, p):
    while True:
        yield rng.random() < p


async def setup(dut, backpressure=0.0, seed=0):
    cocotb.start_soon(Clock(dut.clk_i, 10, units="ns").start())
    for s in ("rd_start_i", "wr_start_i", "rd_addr_i", "rd_rows_i", "rd_row_beats_i", "rd_stride_i",
              "rd_lbase_i", "wr_addr_i", "wr_rows_i", "wr_row_beats_i", "wr_stride_i", "wr_lbase_i"):
        getattr(dut, s).value = 0
    dut.rst_ni.value = 0
    ram = AxiRam(AxiBus.from_prefix(dut, "m_axi"), dut.clk_i, dut.rst_ni, reset_active_level=False,
                 size=MEM)
    if backpressure:
        rng = random.Random(seed)
        for ch in (ram.read_if.ar_channel, ram.read_if.r_channel, ram.write_if.aw_channel,
                   ram.write_if.w_channel, ram.write_if.b_channel):
            ch.set_pause_generator(pause(rng, backpressure))
    for _ in range(3):
        await RisingEdge(dut.clk_i)
    dut.rst_ni.value = 1
    await RisingEdge(dut.clk_i)
    cocotb.start_soon(axi_rules(dut))
    return ram


async def axi_rules(dut):
    """Comprueba cada AR/AW aceptado: <= 256 beats y sin cruzar 4 KB; wlast coherente con awlen."""
    w_lens = []
    w_beat = 0
    while True:
        await RisingEdge(dut.clk_i)
        await ReadOnly()
        for ch in ("ar", "aw"):
            if int(getattr(dut, f"m_axi_{ch}valid").value) and int(getattr(dut, f"m_axi_{ch}ready").value):
                a = int(getattr(dut, f"m_axi_{ch}addr").value)
                n = int(getattr(dut, f"m_axi_{ch}len").value) + 1
                assert a % 8 == 0, f"{ch}: direccion no alineada {a:#x}"
                assert (a & ~0xFFF) == ((a + 8 * n - 1) & ~0xFFF), f"{ch}: cruza 4 KB {a:#x} x{n}"
                if ch == "aw":
                    w_lens.append(n)
        if int(dut.m_axi_wvalid.value) and int(dut.m_axi_wready.value):
            assert w_lens, "W antes de su AW"
            last = int(dut.m_axi_wlast.value)
            assert last == int(w_beat == w_lens[0] - 1), f"wlast mal en beat {w_beat} de {w_lens[0]}"
            w_beat += 1
            if last:
                w_lens.pop(0)
                w_beat = 0


async def start(dut, kind, addr, rows, beats, stride, lbase):
    p = "rd" if kind == "rd" else "wr"
    getattr(dut, f"{p}_addr_i").value = addr
    getattr(dut, f"{p}_rows_i").value = rows
    getattr(dut, f"{p}_row_beats_i").value = beats
    getattr(dut, f"{p}_stride_i").value = stride
    getattr(dut, f"{p}_lbase_i").value = lbase
    getattr(dut, f"{p}_start_i").value = 1
    await RisingEdge(dut.clk_i)
    getattr(dut, f"{p}_start_i").value = 0


async def wait_done(dut, p, timeout=200000):
    for _ in range(timeout):
        await RisingEdge(dut.clk_i)
        await ReadOnly()
        if int(getattr(dut, f"{p}_done_o").value):
            await FallingEdge(dut.clk_i)
            return
    raise AssertionError(f"{p}: no termina")


def rnd_shape(rng, total_beats=None):
    """Forma 2D aleatoria: filas, beats por fila, paso >= fila (todo en palabras de 8 bytes)."""
    if total_beats is None:
        beats = rng.choice([1, 2, 3, 8, 18, 31, 72, 255, 256, 257, 600])
        rows = rng.randint(1, max(1, min(64, 4000 // beats)))
    else:
        divs = [d for d in range(1, total_beats + 1) if total_beats % d == 0 and total_beats // d <= 4096]
        beats = rng.choice(divs)
        rows = total_beats // beats
    stride = beats + rng.choice([0, 0, 1, 5, 64, 300])
    if stride * 8 * rows > MEM // 2 - 64:              # que quepa en media memoria simulada
        stride = beats
    return rows, beats, stride


async def roundtrip(dut, ram, rng, n_jobs):
    for k in range(n_jobs):
        rows, beats, stride = rnd_shape(rng)
        total = rows * beats
        src = rng.randrange(0, MEM // 2 - stride * 8 * rows - 8, 8)
        data = bytes(rng.getrandbits(8) for _ in range(stride * 8 * rows))
        ram.write(src, data)
        lbase = rng.randrange(0, 4096 - total + 1)
        await start(dut, "rd", src, rows, beats, stride * 8, lbase)
        await wait_done(dut, "rd")
        wrows, wbeats, wstride = rnd_shape(rng, total)
        dst = rng.randrange(MEM // 2, MEM - wstride * 8 * wrows - 8, 8)
        ram.write(dst, bytes(wstride * 8 * wrows))
        await start(dut, "wr", dst, wrows, wbeats, wstride * 8, lbase)
        await wait_done(dut, "wr")
        exp = b"".join(data[r * stride * 8:(r * stride + beats) * 8] for r in range(rows))
        got = b"".join(ram.read(dst + r * wstride * 8, wbeats * 8) for r in range(wrows))
        assert got == exp, f"trabajo {k}: {rows}x{beats} -> {wrows}x{wbeats} distinto"
        assert int(dut.err_o.value) == 0
    dut._log.info(f"{n_jobs} trabajos de ida y vuelta OK")


@cocotb.test()
async def ida_vuelta_sin_contrapresion(dut):
    ram = await setup(dut)
    await roundtrip(dut, ram, random.Random(1), NJ)


@cocotb.test()
async def ida_vuelta_con_contrapresion(dut):
    ram = await setup(dut, backpressure=0.4, seed=2)
    await roundtrip(dut, ram, random.Random(3), NJ)


@cocotb.test()
async def lectura_y_escritura_a_la_vez(dut):
    """Mientras se escribe la region A del buffer local, se lee otra cosa en la region B."""
    ram = await setup(dut, backpressure=0.2, seed=4)
    rng = random.Random(5)
    a = bytes(rng.getrandbits(8) for _ in range(8 * 1024))
    b = bytes(rng.getrandbits(8) for _ in range(8 * 1024))
    ram.write(0x0000, a)
    ram.write(0x4000, b)
    await start(dut, "rd", 0x0000, 4, 256, 2048, 0)          # A -> local[0..1023]
    await wait_done(dut, "rd")
    await start(dut, "wr", 0x80000, 1, 1024, 8192, 0)       # local[0..1023] -> 0x80000
    await start(dut, "rd", 0x4000, 8, 128, 1024, 2048)       # B -> local[2048..3071] a la vez
    await wait_done(dut, "rd")
    while int(dut.wr_busy_o.value):
        await RisingEdge(dut.clk_i)
    await start(dut, "wr", 0xA0000, 1, 1024, 8192, 2048)
    await wait_done(dut, "wr")
    assert ram.read(0x80000, 8192) == a
    assert ram.read(0xA0000, 8192) == b
    dut._log.info("lectura y escritura simultaneas OK")


@cocotb.test()
async def rendimiento(dut):
    """Sin contrapresion: 4096 palabras de ida y vuelta, ciclos por palabra."""
    ram = await setup(dut)
    ram.write(0, bytes(range(256)) * 128)
    t0 = cocotb.utils.get_sim_time("ns")
    await start(dut, "rd", 0, 1, 4096, 32768, 0)
    await wait_done(dut, "rd")
    t1 = cocotb.utils.get_sim_time("ns")
    await start(dut, "wr", 0x80000, 1, 4096, 32768, 0)
    await wait_done(dut, "wr")
    t2 = cocotb.utils.get_sim_time("ns")
    dut._log.info(f"lectura 4096 palabras: {(t1 - t0) / 10:.0f} ciclos; escritura: {(t2 - t1) / 10:.0f} ciclos")
    assert (t1 - t0) / 10 < 4096 * 1.2 and (t2 - t1) / 10 < 4096 * 1.2
