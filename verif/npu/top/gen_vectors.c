// Copyright 2026 Joboscan Projects SL
// SPDX-License-Identifier: Apache-2.0
//
// Uso: gcc -O2 -I<dir de eyenet.c y sus .h> gen_vectors.c -o gen && ./gen vectors/eyenet_pw.bin
// Genera los vectores de las capas 1x1 reales de EyeNet: entrada, pesos, parametros y salida
// exacta (calculada por el C de referencia, que es bit a bit igual a golden_eyenet.py).
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#define EYES_NO_MAIN
#include "eyenet.c"
#include "eyenet_golden.h"
static void w32(FILE *f, int32_t v) { fwrite(&v, 4, 1, f); }
int main(int argc, char **argv) {
    FILE *f = fopen(argv[1], "wb");
    for (int g = 0; g < EYENET_NGOLD; ++g) {
        const uint8_t *x = EYENET_GOLD_IN + g * 96 * 96;
        static uint8_t a[A_BYTES], b2[A_BYTES];
        static int32_t out[3 * 12 * 12];
        uint8_t *bufs[2] = {a, b2};
        for (int i = 0; i < EYENET_NLAYERS; ++i) {
            const eyenet_layer_t *L = &EYENET_LAYERS[i];
            uint8_t *y = bufs[i & 1];
            if (L->type == EYENET_CONV3) layer_conv3(L, x, y);
            else if (L->type == EYENET_DW3) layer_dw3(L, x, y);
            else layer_pw(L, x, y, out);
            if (L->type == EYENET_PW) {
                const int C = L->cin, O = L->cout, P = L->hin * L->hin;
                w32(f, g); w32(f, i); w32(f, C); w32(f, O); w32(f, P); w32(f, L->m ? 0 : 1);
                fwrite(x, 1, C * P, f);
                fwrite(L->w, 1, O * C, f);
                fwrite(L->b, 4, O, f);
                for (int o = 0; o < O; ++o) w32(f, L->m ? L->m[o] : 0);
                for (int o = 0; o < O; ++o) { uint8_t s = L->m ? L->sh[o] : 0; fwrite(&s, 1, 1, f); }
                if (L->m) fwrite(y, 1, O * P, f); else fwrite(out, 4, O * P, f);
            }
            x = y;
        }
        if (memcmp(out, EYENET_GOLD_OUT + g * 3 * 12 * 12, sizeof out)) { printf("golden %d: salida final DISTINTA\n", g); return 1; }
        printf("golden %d: salida final igual a EYENET_GOLD_OUT\n", g);
    }
    fclose(f);
    return 0;
}
