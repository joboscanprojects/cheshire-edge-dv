# P2 · Paso 5: EyeNet con edge_npu (1x1) + edge_cvxif (3x3)

- `eyenet.c` con `-DEYENET_NPU` manda las 7 capas 1x1 (L2, L4, L6, L8, L10, L11, L12) a edge_npu:
  - X es la activación CHW tal cual ([C][P], P = hin·hin) y la NPU escribe Y en CHW, así que no hay que reordenar nada (con P3 hacía falta `pw_to_hwc`).
  - `eyenet_npu_init()` traspone los pesos a [C][O8] (14 KB) y empaqueta {b, M, sh}, una sola vez.
  - L12 (sin requant) sale en int32. Si `out` no está alineado a 8, la NPU escribe en un buffer interno y se copia.
  - Si la NPU no está (bitstream sin P2), o una capa se sale de los límites, la capa va a la CPU / edge_cvxif como antes.
  - Si hay un error AXI, la capa se repite en la CPU y se cuenta en `eyenet_npu_errors`.
- `eyenet_use_npu` (por defecto 1) permite cambiar en tiempo de ejecución, sin recompilar.
- `edge_npu.h` fuera de RISC-V es un modelo software que lee la memoria con el mismo formato del hardware. Con él, el selftest de EyeNet da 2/2 bit a bit en el PC con la NPU, con NPU + CV-X-IF y sin ninguno de los dos.
- `eyenet_npu_app.c` compara v2 (C), v5 (P3), v6 (P2 + 3x3 en C) y v7 (P2 + P3).
