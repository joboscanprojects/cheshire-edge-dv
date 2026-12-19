// Copyright 2026 Joboscan Projects SL
// SPDX-License-Identifier: Apache-2.0
//
// Prueba del detector contra los vectores golden: checksum de cada capa y salida int32 bit a bit.
// En el PC:  gcc -O2 -o eyenet_test eyenet_test.c eyenet.c && ./eyenet_test
#include "eyenet.h"
#include "eyenet_golden.h"
#include "eyenet_params.h"

#ifndef EYES_PRINTF
#include <stdio.h>
#define EYES_PRINTF printf
#endif

static int32_t eyenet_test_out[3 * 12 * 12];

int eyenet_selftest(void) {
    int fails = 0;
    for (int n = 0; n < EYENET_NGOLD; ++n) {
        eyenet_trace_t t;
        eyenet_run(EYENET_GOLD_IN + n * EYENET_IN * EYENET_IN, eyenet_test_out, &t);
        int bad = 0;
        for (int i = 0; i < EYENET_NLAYERS - 1; ++i)
            if (t.ck[i] != EYENET_GOLD_CK[n * (EYENET_NLAYERS - 1) + i]) {
                EYES_PRINTF("  v%d capa %d distinta\r\n", n, i);
                bad = 1;
                break;
            }
        for (int i = 0; i < 3 * 144; ++i)
            if (eyenet_test_out[i] != EYENET_GOLD_OUT[n * 432 + i]) {
                EYES_PRINTF("  v%d salida[%d]: %d en vez de %d\r\n", n, i, (int)eyenet_test_out[i],
                            (int)EYENET_GOLD_OUT[n * 432 + i]);
                bad = 1;
                break;
            }
        eyenet_det_t d[16], e[2];
        int nd = eyenet_decode(eyenet_test_out, d, 16);
        EYES_PRINTF("golden %d: %d ojos", n, nd);
        for (int k = 0; k < nd; ++k)
            EYES_PRINTF(" (%d,%d %d%%)", (int)(d[k].x + 0.5f), (int)(d[k].y + 0.5f), (int)(d[k].score * 100 + 0.5f));
        EYES_PRINTF("%s  %s\r\n", eyenet_pick_pair(d, nd, e) ? ", pareja OK" : ", sin pareja",
                    bad ? "DISTINTO" : "bit a bit OK");
        fails += bad;
    }
    EYES_PRINTF("selftest detector: %d/%d vectores identicos\r\n", EYENET_NGOLD - fails, EYENET_NGOLD);
    return fails;
}

#ifndef EYES_NO_MAIN
int main(void) { return eyenet_selftest() ? 1 : 0; }
#endif
