#!/usr/bin/env python3
"""P2 paso 6: anade edge_npu (capas 1x1 del detector) a sw/tests/arducam_eyes_cvxif.c.
-DP2_NPU=0 compila la demo de P3 sin tocar nada mas. Ejecutar desde la raiz del repo."""
import sys
p = "sw/tests/arducam_eyes_cvxif.c"
s = open(p).read()
if "P2_NPU" in s:
    sys.exit("ya parcheado")
def rep(old, new):
    global s
    if s.count(old) != 1:
        sys.exit(f"no encuentro (o esta repetido): {old[:60]!r}")
    s = s.replace(old, new)
rep('#define EYENET_BUF_ADDR 0x80E00000UL', '''#ifndef P2_NPU
#define P2_NPU 1                        // 1 = capas 1x1 del detector en el acelerador edge_npu (P2)
#endif
#if P2_NPU
#define EYENET_NPU
#endif
#define EYENET_BUF_ADDR 0x80E00000UL''')
rep('''v15 (P3 edge_cvxif: %s) ==  core %d MHz\\r\\n",
           P3_CVXIF ? "SI" : "NO",''', '''v16 (P3 edge_cvxif: %s, P2 edge_npu: %s) ==  core %d MHz\\r\\n",
           P3_CVXIF ? "SI" : "NO", P2_NPU ? "SI" : "NO",''')
rep('''    printf("%s\\r\\n", bad ? "REDES: FALLO en los vectores golden" : "REDES: OK (bit a bit)");''',
'''    printf("%s\\r\\n", bad ? "REDES: FALLO en los vectores golden" : "REDES: OK (bit a bit)");
#if P2_NPU
    printf("edge_npu: %d capas 1x1 del detector en el acelerador%s\\r\\n", eyenet_npu_init(),
           eyenet_npu_init() ? "" : " (NO PRESENTE: todo en CPU/edge_cvxif)");
#endif''')
open(p, "w").write(s)
print("OK: arducam_eyes_cvxif.c -> v16 (P2_NPU)")
