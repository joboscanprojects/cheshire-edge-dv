// Copyright 2026 Joboscan Projects SL
// SPDX-License-Identifier: Apache-2.0
//
// P3, paso 1: comprobar en placa el camino CVA6 -> CV-X-IF -> coprocesador de ejemplo.
//
// Instrucciones del cvxif_example_coprocessor (opcode custom-3 = 0x7B, funct3 = 1):
//   funct7 = 0  cus_add        rd = rs1 + rs2
//   funct7 = 1  cus_double_rs1 rd = rs1 + rs1
//   funct7 = 2  cus_double_rs2 rd = rs2 + rs2
//   funct7 = 3  cus_add_multi  rd = rs1 + rs2
//   funct3 = 0, funct7 = 0     cus_nop (sin escritura)
// Se codifican con la directiva .insn del ensamblador, sin tocar el compilador.
//
//   make sw/tests/cvxif_hello.gpt.bin CHS_SW_GCC_BINROOT=/opt/riscv64/bin
#include "regs/cheshire.h"
#include "dif/clint.h"
#include "dif/uart.h"
#include "params.h"
#include "util.h"
#include "printf.h"

#define CUS_R(f7, a, b) ({ uint64_t _r; \
    asm volatile(".insn r 0x7b, 1, " #f7 ", %0, %1, %2" : "=r"(_r) : "r"(a), "r"(b)); _r; })

static inline uint64_t cus_add(uint64_t a, uint64_t b)        { return CUS_R(0, a, b); }
static inline uint64_t cus_double_rs1(uint64_t a, uint64_t b) { return CUS_R(1, a, b); }
static inline uint64_t cus_double_rs2(uint64_t a, uint64_t b) { return CUS_R(2, a, b); }
static inline uint64_t cus_add_multi(uint64_t a, uint64_t b)  { return CUS_R(3, a, b); }
static inline void cus_nop(void) { asm volatile(".insn r 0x7b, 0, 0, x0, x0, x0"); }

static uint64_t lcg = 0x1234567887654321ull;
static uint64_t rnd(void) {
    lcg = lcg * 6364136223846793005ull + 1442695040888963407ull;
    return lcg;
}

int main(void) {
    uint64_t rtc_freq = CHS_REGS->rtc_freq.f.ref_freq;
    uint64_t core_freq = clint_get_core_freq(rtc_freq, 2500);
    uart_init(&__uart_base_addr__, core_freq, __BOOT_BAUDRATE);
    printf("\r\n== P3 paso 1: CV-X-IF con el coprocesador de ejemplo ==\r\n");

    // 1) un caso a mano
    uint64_t r = cus_add(40, 2);
    printf("cus_add(40, 2) = %d %s\r\n", (int)r, r == 42 ? "OK" : "FALLO");
    cus_nop();
    printf("cus_nop: OK (no ha dado excepcion)\r\n");

    // 2) 1000 casos aleatorios de 64 bits por instruccion
    const char *name[4] = {"cus_add", "cus_double_rs1", "cus_double_rs2", "cus_add_multi"};
    int fails = 0;
    for (int op = 0; op < 4; ++op) {
        int bad = 0;
        for (int i = 0; i < 1000; ++i) {
            uint64_t a = rnd(), b = rnd(), got, exp;
            switch (op) {
                case 0: got = cus_add(a, b);        exp = a + b; break;
                case 1: got = cus_double_rs1(a, b); exp = a + a; break;
                case 2: got = cus_double_rs2(a, b); exp = b + b; break;
                default: got = cus_add_multi(a, b); exp = a + b; break;
            }
            if (got != exp && bad++ < 3)
                printf("  %s: %lx + %lx -> %lx (esperado %lx)\r\n", name[op],
                       (unsigned long)a, (unsigned long)b, (unsigned long)got, (unsigned long)exp);
        }
        printf("%-15s 1000 casos: %s (%d fallos)\r\n", name[op], bad ? "FALLO" : "OK", bad);
        fails += bad;
    }

    // 3) latencia: cadena de 1000 sumas dependientes, en el nucleo y en el coprocesador
    uint64_t x = 1, t0 = get_mcycle();
    for (int i = 0; i < 1000; ++i) asm volatile("add %0, %0, %1" : "+r"(x) : "r"(i));
    uint64_t t_core = get_mcycle() - t0;
    uint64_t y = 1;
    t0 = get_mcycle();
    for (int i = 0; i < 1000; ++i) y = cus_add(y, (uint64_t)i);
    uint64_t t_cop = get_mcycle() - t0;
    printf("1000 sumas dependientes: nucleo %d ciclos, coprocesador %d ciclos (%d.%d ciclos/instr)\r\n",
           (int)t_core, (int)t_cop, (int)(t_cop / 1000), (int)(t_cop / 100 % 10));
    printf("comprobacion cadena: %s\r\n", x == y ? "OK" : "FALLO");
    fails += x != y;

    printf(fails ? "RESULTADO: FALLO\r\n" : "RESULTADO: OK\r\n");
    return fails;
}
