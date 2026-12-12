"""cocotb: edge_cvxif_coprocessor por la interfaz CV-X-IF (issue/register -> result).

Comprueba la decodificacion (incluido el rechazo de instrucciones ajenas), el protocolo
(issue_ready, accept, writeback, register_read, espera de operandos) y los resultados
contra el modelo de referencia, con instrucciones seguidas y con huecos.
"""
import os
import random
import sys

import cocotb
from cocotb.clock import Clock
from cocotb.triggers import FallingEdge, RisingEdge, Timer

sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", "model"))
import edge_ref as ref  # noqa: E402

N = int(os.environ.get("N_RANDOM", "5000"))
ID_MASK = 7


async def reset(dut):
    cocotb.start_soon(Clock(dut.clk_i, 10, units="ns").start())
    for s in ("issue_valid_i", "issue_instr_i", "issue_id_i", "rs1_i", "rs2_i",
              "compressed_valid_i", "compressed_instr_i"):
        getattr(dut, s).value = 0
    dut.rs_valid_i.value = 0b11
    dut.rst_ni.value = 0
    for _ in range(3):
        await RisingEdge(dut.clk_i)
    dut.rst_ni.value = 1
    await FallingEdge(dut.clk_i)


def expected(funct7, a, b):
    v = ref.dot8(a, b) if funct7 == ref.FUNCT7_DOT8 else ref.requant(a, b)
    return ref.to_u64(v)


async def issue(dut, instr, a, b, tag, rs_valid=0b11):
    """Aplica una emision en el flanco de bajada y devuelve las respuestas combinacionales."""
    dut.issue_valid_i.value = 1
    dut.issue_instr_i.value = instr
    dut.issue_id_i.value = tag & ID_MASK
    dut.rs1_i.value = a
    dut.rs2_i.value = b
    dut.rs_valid_i.value = rs_valid
    await Timer(1, units="ns")
    return (int(dut.issue_ready_o.value), int(dut.accept_o.value),
            int(dut.writeback_o.value), int(dut.register_read_o.value))


async def idle(dut):
    dut.issue_valid_i.value = 0
    dut.rs_valid_i.value = 0b11


@cocotb.test()
async def instrucciones_validas(dut):
    """dot8 / requant con campos rd/rs aleatorios, un ciclo entre emisiones o seguidas."""
    await reset(dut)
    rng = random.Random(10)
    errors = 0
    for i in range(N):
        f7 = rng.choice([ref.FUNCT7_DOT8, ref.FUNCT7_REQUANT])
        rd = rng.randint(0, 31)
        instr = ref.encode_r(f7, rng.randint(0, 31), rng.randint(0, 31), rd)
        a = rng.getrandbits(64)
        if f7 == ref.FUNCT7_REQUANT and rng.random() < 0.7:
            b = ref.requant_operands(rng.randint(1 << 14, 1 << 15), rng.randint(18, 27))
        else:
            b = rng.getrandbits(64)
        ready, acc, wb, rr = await issue(dut, instr, a, b, i)
        assert (ready, acc, wb, rr) == (1, 1, 1, 0b11), f"respuesta issue {ready, acc, wb, rr}"
        await FallingEdge(dut.clk_i)
        if rng.random() < 0.3:          # hueco: valid baja un ciclo
            await idle(dut)
        exp = expected(f7, a, b)
        got = (int(dut.result_valid_o.value), int(dut.result_we_o.value),
               int(dut.result_rd_o.value), int(dut.result_id_o.value), int(dut.result_data_o.value))
        if got != (1, 1, rd, i & ID_MASK, exp):
            errors += 1
            if errors <= 5:
                dut._log.error(f"#{i} f7={f7:#x} a={a:#x} b={b:#x}: {got}, esperado data={exp:#x} rd={rd}")
        if int(dut.issue_valid_i.value) == 0:
            await FallingEdge(dut.clk_i)
            assert int(dut.result_valid_o.value) == 0, "resultado sin emision"
    await idle(dut)
    assert errors == 0, f"{errors} errores de {N}"
    dut._log.info(f"{N} instrucciones OK")


@cocotb.test()
async def rechaza_instrucciones_ajenas(dut):
    """Lo que no es dot8/requant se rechaza: accept = 0, issue_ready = 1, sin resultado."""
    await reset(dut)
    ajenas = {
        "cus_add (ejemplo)":     ref.encode_r(0x00, 2, 1, 3),
        "cus_nop (ejemplo)":     ref.encode_r(0x00, 0, 0, 0, funct3=0),
        "funct7 = 0x12":         ref.encode_r(0x12, 2, 1, 3),
        "dot8 con funct3 = 2":   ref.encode_r(0x10, 2, 1, 3, funct3=2),
        "dot8 en custom-0":      ref.encode_r(0x10, 2, 1, 3, opcode=0x0B),
        "add x3, x1, x2":        ref.encode_r(0x00, 2, 1, 3, funct3=0, opcode=0x33),
        "fmadd (opcode 0x43)":   0x0020_8043,
    }
    rng = random.Random(11)
    for _ in range(500):
        ins = rng.getrandbits(32)
        if (ins & 0xFE00_707F) not in (0x2000_107B, 0x2200_107B):
            ajenas[f"aleatoria {ins:#010x}"] = ins
    for name, ins in ajenas.items():
        ready, acc, wb, _ = await issue(dut, ins, 1, 1, 0)
        assert (ready, acc, wb) == (1, 0, 0), f"{name}: ready={ready} accept={acc} wb={wb}"
        await FallingEdge(dut.clk_i)
        await idle(dut)
        assert int(dut.result_valid_o.value) == 0, f"{name}: ha producido resultado"
    dut._log.info(f"{len(ajenas)} instrucciones ajenas rechazadas")


@cocotb.test()
async def espera_operandos(dut):
    """Con rs_valid incompleto no hay ready ni resultado; al llegar los operandos, si."""
    await reset(dut)
    a = ref.pack_u8([1, 2, 3, 4, 5, 6, 7, 8])
    b = ref.pack_u8([1, 0xFF, 2, 0xFE, 3, 0xFD, 4, 0xFC])
    instr = ref.encode_r(ref.FUNCT7_DOT8, 2, 1, 5)
    for rs_valid in (0b00, 0b01, 0b10):
        for _ in range(3):
            ready, acc, _, _ = await issue(dut, instr, a, b, 3, rs_valid)
            assert (ready, acc) == (0, 1), f"rs_valid={rs_valid:02b}: ready={ready}"
            await FallingEdge(dut.clk_i)
            assert int(dut.result_valid_o.value) == 0, "resultado con operandos no validos"
    ready, _, _, _ = await issue(dut, instr, a, b, 3, 0b11)
    assert ready == 1
    await FallingEdge(dut.clk_i)
    await idle(dut)
    assert int(dut.result_valid_o.value) == 1
    assert int(dut.result_data_o.value) == ref.to_u64(ref.dot8(a, b))
    assert int(dut.result_rd_o.value) == 5


@cocotb.test()
async def no_acepta_comprimidas(dut):
    await reset(dut)
    rng = random.Random(12)
    for _ in range(300):
        dut.compressed_valid_i.value = 1
        dut.compressed_instr_i.value = rng.getrandbits(16)
        await Timer(1, units="ns")
        assert int(dut.compressed_accept_o.value) == 0
        await FallingEdge(dut.clk_i)
    dut.compressed_valid_i.value = 0
