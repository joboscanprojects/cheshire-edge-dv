// Copyright 2026 Joboscan Projects SL
// SPDX-License-Identifier: Apache-2.0
//
// Prueba del clasificador contra los vectores golden: checksums por capa, GAP y FC bit a bit.
// En el PC:  gcc -O2 -o eyes_cls_test eyes_cls_test.c eyes_cls.c -lm && ./eyes_cls_test
// En Cheshire se llama a eyes_cls_selftest() desde la app (usa printf de Cheshire).
#include "eyes_cls.h"
#include "eyes_golden.h"

#ifndef EYES_PRINTF
#include <stdio.h>
#define EYES_PRINTF printf
#endif

int eyes_cls_selftest(void) {
    const uint32_t *ckc[4] = {EYES_GOLD_CK_L0_CONV_U8, EYES_GOLD_CK_L1_CONV_U8,
                              EYES_GOLD_CK_L2_CONV_U8, EYES_GOLD_CK_L3_CONV_U8};
    const uint32_t *ckp[3] = {EYES_GOLD_CK_L0_POOL_U8, EYES_GOLD_CK_L1_POOL_U8,
                              EYES_GOLD_CK_L2_POOL_U8};
    int fails = 0;
    for (int n = 0; n < EYES_NGOLD; ++n) {
        eyes_trace_t t;
        float p;
        int cls = eyes_cls_run(EYES_GOLD_IN + n * EYES_IN_W * EYES_IN_H, &p, &t);
        int bad = 0;
        for (int i = 0; i < 4; ++i)
            if (t.ck_conv[i] != ckc[i][n]) { EYES_PRINTF("  v%d conv%d distinta\r\n", n, i); bad = 1; }
        for (int i = 0; i < 3; ++i)
            if (t.ck_pool[i] != ckp[i][n]) { EYES_PRINTF("  v%d pool%d distinta\r\n", n, i); bad = 1; }
        for (int i = 0; i < 32; ++i)
            if (t.gap[i] != EYES_GOLD_GAP[n * 32 + i]) { EYES_PRINTF("  v%d gap[%d]\r\n", n, i); bad = 1; break; }
        for (int k = 0; k < 2; ++k)
            if (t.fc_acc[k] != EYES_GOLD_FC[n * 2 + k]) { EYES_PRINTF("  v%d fc[%d]\r\n", n, k); bad = 1; }
        EYES_PRINTF("golden %d: etiqueta %d, clase %d, p(cerrados) %d%%  %s\r\n", n,
                    EYES_GOLD_LABEL[n], cls, (int)(p * 100 + 0.5f), bad ? "DISTINTO" : "bit a bit OK");
        fails += bad;
    }
    EYES_PRINTF("selftest clasificador: %d/%d vectores identicos\r\n", EYES_NGOLD - fails, EYES_NGOLD);
    return fails;
}

#ifndef EYES_NO_MAIN
int main(void) { return eyes_cls_selftest() ? 1 : 0; }
#endif
