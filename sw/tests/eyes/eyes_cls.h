// Copyright 2026 Joboscan Projects SL
// SPDX-License-Identifier: Apache-2.0
//
// EyeNet INT8 (03_drowsiness): franja de ojos 64x32 uint8 -> abiertos / cerrados.
// Aritmetica entera identica a golden_eyes.py (requant fixed, M_int de 16 bits).
#pragma once
#include <stdint.h>

#define EYES_IN_W 64
#define EYES_IN_H 32

typedef struct {
    // Checksums por capa (mismo calculo que gen_eyes_c.py), para depurar contra golden
    uint32_t ck_conv[4], ck_pool[3];
    uint8_t gap[32];
    int32_t fc_acc[2];
} eyes_trace_t;

// in: 32 filas x 64 columnas, uint8 (pixel en bruto, como en el entrenamiento).
// Devuelve la clase (0 = abiertos, 1 = cerrados). p_close (opcional): softmax de "cerrados".
// trace (opcional): rellena los checksums y salidas intermedias.
// 0 (por defecto) = convolucion optimizada; 1 = referencia directa (lenta). Mismo resultado.
extern int eyes_use_ref;
extern uint64_t (*eyes_clock)(void);   // contador de ciclos opcional para medir cada conv
extern uint64_t eyes_conv_cyc[4];
#ifdef EYES_CVXIF
extern int eyes_use_cvxif;   // 1 = convoluciones con el coprocesador edge_cvxif (P3)
#endif

int eyes_cls_run(const uint8_t *in, float *p_close, eyes_trace_t *trace);
