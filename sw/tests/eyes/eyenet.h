// Copyright 2026 Joboscan Projects SL
// SPDX-License-Identifier: Apache-2.0
//
// Detector de ojos EyeNet INT8 (06_eye_detection): imagen gris 96x96 uint8 ->
// salida int32 [3][12][12] (mapa de calor, dx, dy) -> centros de los ojos.
// Aritmetica entera identica a golden_eyenet.py (requant fixed, M_int de 16 bits).
#pragma once
#include <stdint.h>

#define EYENET_IN 96
#define EYENET_GRID 12
#define EYENET_CELL 8

enum { EYENET_CONV3 = 0, EYENET_DW3 = 1, EYENET_PW = 2 };

typedef struct {
    uint8_t type, stride;
    uint16_t cin, cout, hin, hout;           // imagenes cuadradas: hin x hin -> hout x hout
    const int8_t *w;                         // conv3: [O][1][3][3]  dw3: [C][1][3][3]  pw: [O][C]
    const int32_t *b;
    const int32_t *m;                        // NULL en la ultima capa (salida int32)
    const uint8_t *sh;
} eyenet_layer_t;

typedef struct {
    float x, y, score;                       // en pixeles de la imagen 96x96
} eyenet_det_t;

// Checksums por capa (para comparar con los golden); hasta 16 capas
typedef struct {
    uint32_t ck[16];
    uint64_t cyc[16];                        // ciclos por capa (si eyenet_clock != 0)
} eyenet_trace_t;

// Reloj opcional para medir cada capa (en Cheshire: get_mcycle)
extern uint64_t (*eyenet_clock)(void);

// in: 96x96 uint8. out: 3*12*12 acumuladores int32 de la ultima capa.
void eyenet_run(const uint8_t *in, int32_t *out, eyenet_trace_t *trace);

// Maximos locales 3x3 del mapa de calor por encima del umbral (como model.decode).
// Devuelve el numero de detecciones (como mucho max_det).
int eyenet_decode(const int32_t *out, eyenet_det_t *dets, int max_det);

// Mejor pareja de ojos: casi horizontal (|dy| <= 0.35 d) y 8 <= d <= 32 px (como pick_pair).
// Devuelve 1 si la encuentra y deja los dos ojos en e[0], e[1].
int eyenet_pick_pair(const eyenet_det_t *dets, int n, eyenet_det_t e[2]);

extern int eyenet_use_ref;
#ifdef EYENET_CVXIF
extern int eyenet_use_npu;   // acelerador edge_npu (P2): capas 1x1 (con -DEYENET_NPU)
extern int eyenet_npu_errors;
int eyenet_npu_init(void);   // empaqueta pesos (una vez); devuelve 0 si no hay acelerador
extern int eyenet_use_cvxif; // coprocesador edge_cvxif (P3): bit 0 capas 1x1, bit 1 capas 3x3, bit 2/3 kernels B en 1x1/3x3
#endif   // 1 = kernels de referencia (directos, lentos), para comparar
