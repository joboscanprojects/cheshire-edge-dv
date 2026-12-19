// Copyright 2026 Joboscan Projects SL
// SPDX-License-Identifier: Apache-2.0
//
// P3: rendimiento de la interfaz CV-X-IF del CVA6 con edge_cvxif.
// Pregunta: ¿puede el CVA6 tener varias instrucciones del coprocesador en vuelo a la vez?
// Cada prueba ejecuta 1000 x 16 instrucciones con los operandos ya en registros (sin cargas)
// y mide ciclos por instruccion:
//   T1 dot8 independientes   (rd distintos, mismos rs)         -> si < 3 ciclos, hay solape
//   T2 dot8 dependientes     (rd de una = rs1 de la siguiente) -> latencia completa
//   T3 dot8 + 3 add independientes entre cada una              -> ¿sigue la CPU mientras tanto?
//   T4 add independientes    (referencia del nucleo)
//   T5 mul independientes    (referencia: multiplicador del nucleo, segmentado)
//   T6 dot8 + 3 add, con el siguiente dot8 independiente de los add
// Memoria (array de 2 KB, ya en la cache de datos):
//   T7  ld independientes                 T8  ld + uso inmediato (add que depende del ld)
//   T9  ld + dot8 que usa el dato         T10 4 ld adelantados y luego 4 dot8 (como pw1x1)
//   T11 lbu independientes                T12 sb consecutivos   T13 sd consecutivos
//   T14 sd + ld alternos (¿bloquea la escritura a las cargas?)
//
//   make sw/tests/cvxif_tput.gpt.bin
#include "regs/cheshire.h"
#include "dif/clint.h"
#include "dif/uart.h"
#include "params.h"
#include "util.h"
#include "printf.h"

#define D8(rd, a, b) ".insn r 0x7b, 1, 0x10, " rd ", " a ", " b "\n"
#define X4(s) s s s s
#define N_IT 1000

#define CLOB "t0", "t1", "t2", "t3", "t4", "t5", "t6", "s2", "s3", "s4", "s5"

static uint64_t run(int test, uint64_t a, uint64_t b) {
    uint64_t t0 = get_mcycle();
    for (int i = 0; i < N_IT; ++i) {
        switch (test) {
        case 1:   // 16 dot8 independientes
            asm volatile(X4(D8("t0", "%0", "%1") D8("t1", "%0", "%1") D8("t2", "%0", "%1") D8("t3", "%0", "%1"))
                         :: "r"(a), "r"(b) : CLOB);
            break;
        case 2:   // 16 dot8 en cadena
            asm volatile("mv t0, %0\n" X4(D8("t0", "t0", "%1") D8("t0", "t0", "%1") D8("t0", "t0", "%1") D8("t0", "t0", "%1"))
                         :: "r"(a), "r"(b) : CLOB);
            break;
        case 3:   // 16 x (dot8 + 3 add independientes)
            asm volatile(X4(X4(D8("t0", "%0", "%1") "add t4, %0, %1\n add t5, %0, %1\n add t6, %0, %1\n"))
                         :: "r"(a), "r"(b) : CLOB);
            break;
        case 4:   // 16 add independientes
            asm volatile(X4("add t0, %0, %1\n add t1, %0, %1\n add t2, %0, %1\n add t3, %0, %1\n")
                         :: "r"(a), "r"(b) : CLOB);
            break;
        case 5:   // 16 mul independientes
            asm volatile(X4("mul t0, %0, %1\n mul t1, %0, %1\n mul t2, %0, %1\n mul t3, %0, %1\n")
                         :: "r"(a), "r"(b) : CLOB);
            break;
        default:  // 16 x (dot8 a t0..t3 rotando + 3 add que no usan su resultado)
            asm volatile(X4(D8("t0", "%0", "%1") "add t4, %0, %1\n add t5, %0, %1\n add t6, %0, %1\n"
                            D8("t1", "%0", "%1") "add s2, %0, %1\n add s3, %0, %1\n add s4, %0, %1\n"
                            D8("t2", "%0", "%1") "add t4, %0, %1\n add t5, %0, %1\n add t6, %0, %1\n"
                            D8("t3", "%0", "%1") "add s2, %0, %1\n add s3, %0, %1\n add s4, %0, %1\n")
                         :: "r"(a), "r"(b) : CLOB);
            break;
        }
    }
    return get_mcycle() - t0;
}


static uint64_t buf[256] __attribute__((aligned(64)));      // 2 KB

#define LD(rd, off) "ld " rd ", " #off "(%0)\n"
static uint64_t run_mem(int test) {
    uint64_t b = 0x01FF02FE03FD04FCull;
    uint64_t t0 = get_mcycle();
    for (int i = 0; i < N_IT; ++i) {
        switch (test) {
        case 7:   // 16 ld independientes
            asm volatile(LD("t0",0) LD("t1",8) LD("t2",16) LD("t3",24) LD("t4",32) LD("t5",40) LD("t6",48) LD("s2",56)
                         LD("t0",64) LD("t1",72) LD("t2",80) LD("t3",88) LD("t4",96) LD("t5",104) LD("t6",112) LD("s2",120)
                         :: "r"(buf) : CLOB);
            break;
        case 8:   // 8 x (ld + add que usa el dato)
            asm volatile(X4(LD("t0",0) "add t1, t0, %1\n" LD("t2",8) "add t3, t2, %1\n") :: "r"(buf), "r"(b) : CLOB);
            break;
        case 9:   // 8 x (ld + dot8 con el dato)
            asm volatile(X4(LD("t0",0) D8("t1", "t0", "%1") LD("t2",8) D8("t3", "t2", "%1")) :: "r"(buf), "r"(b) : CLOB);
            break;
        case 10:  // 2 x (4 ld adelantados + 4 dot8): 16 instr
            asm volatile(X4(LD("t0",0) LD("t1",8) LD("t2",16) LD("t3",24)
                            D8("t4","t0","%1") D8("t5","t1","%1") D8("t6","t2","%1") D8("s2","t3","%1"))
                         :: "r"(buf), "r"(b) : CLOB);
            break;
        case 11:  // 16 lbu independientes
            asm volatile(X4("lbu t0, 0(%0)\n lbu t1, 1(%0)\n lbu t2, 2(%0)\n lbu t3, 3(%0)\n") :: "r"(buf) : CLOB);
            break;
        case 12:  // 16 sb consecutivos
            asm volatile(X4("sb %1, 0(%0)\n sb %1, 1(%0)\n sb %1, 2(%0)\n sb %1, 3(%0)\n") :: "r"(buf), "r"(b) : CLOB, "memory");
            break;
        case 13:  // 16 sd consecutivos
            asm volatile(X4("sd %1, 0(%0)\n sd %1, 8(%0)\n sd %1, 16(%0)\n sd %1, 24(%0)\n") :: "r"(buf), "r"(b) : CLOB, "memory");
            break;
        default:  // 8 x (sd + ld de otra linea)
            asm volatile(X4("sd %1, 0(%0)\n ld t0, 512(%0)\n sd %1, 8(%0)\n ld t1, 520(%0)\n") :: "r"(buf), "r"(b) : CLOB, "memory");
            break;
        }
    }
    return get_mcycle() - t0;
}

static void pr(const char *name, uint64_t cyc, int ninstr) {
    uint64_t n = (uint64_t)N_IT * ninstr;
    printf("%-44s %7d ciclos  %d.%02d ciclos/instr\r\n", name, (int)cyc, (int)(cyc / n),
           (int)(cyc * 100 / n % 100));
}

int main(void) {
    uint64_t rtc_freq = CHS_REGS->rtc_freq.f.ref_freq;
    uint64_t core_freq = clint_get_core_freq(rtc_freq, 2500);
    uart_init(&__uart_base_addr__, core_freq, __BOOT_BAUDRATE);
    printf("\r\n== CV-X-IF: rendimiento de edge_cvxif en el CVA6 ==\r\n");
    uint64_t a = 0x0102030405060708ull, b = 0x01FF02FE03FD04FCull;
    run(1, a, b);                                           // calienta la cache de instrucciones
    pr("T1 dot8 independientes (16/vuelta)", run(1, a, b), 16);
    pr("T2 dot8 en cadena (16/vuelta)", run(2, a, b), 16);
    pr("T3 dot8 + 3 add (64 instr/vuelta)", run(3, a, b), 64);
    pr("T4 add independientes (16/vuelta)", run(4, a, b), 16);
    pr("T5 mul independientes (16/vuelta)", run(5, a, b), 16);
    pr("T6 dot8 rotando rd + 3 add (64 instr/vuelta)", run(6, a, b), 64);
    printf("(ciclos/instr de T3 y T6 por instruccion total; x4 = ciclos por dot8)\r\n");
    for (int i = 0; i < 256; ++i) buf[i] = 0x0807060504030201ull * (i + 1);
    run_mem(7);
    pr("T7  ld independientes (16/vuelta)", run_mem(7), 16);
    pr("T8  ld + add dependiente (16 instr/vuelta)", run_mem(8), 16);
    pr("T9  ld + dot8 dependiente (16 instr/vuelta)", run_mem(9), 16);
    pr("T10 4 ld + 4 dot8 (16 instr/vuelta)", run_mem(10), 16);
    pr("T11 lbu independientes (16/vuelta)", run_mem(11), 16);
    pr("T12 sb consecutivos (16/vuelta)", run_mem(12), 16);
    pr("T13 sd consecutivos (16/vuelta)", run_mem(13), 16);
    pr("T14 sd + ld alternos (16 instr/vuelta)", run_mem(14), 16);
    printf("RESULTADO: OK\r\n");
    return 0;
}
