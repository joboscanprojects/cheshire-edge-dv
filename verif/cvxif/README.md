# Verificación del coprocesador `edge_cvxif` (cocotb + Verilator)

Sin UVM. Modelo de referencia en Python (`model/edge_ref.py`), con la misma aritmética que `rq()` de `eyenet.c` y que `requant_fixed()` de `golden_eyenet.py`.

| Banco | DUT | Qué comprueba |
|---|---|---|
| `alu/`   | `edge_alu` | `dot8` y `requant` con casos límite y 20 000 vectores aleatorios por test, seguidos o con huecos; el monitor compara en orden sin depender de la latencia (3 ciclos); sin `fire` no hay resultado |
| `copro/` | `edge_cvxif_coprocessor` (decodificador del CVA6 + ALU) | Respuesta de emisión (`accept`/`writeback`/`register_read`), resultado con `rd`/`id`, rechazo de instrucciones ajenas (las del ejemplo, otros opcodes, 500 aleatorias), espera de operandos (`rs_valid`) y comprimidas rechazadas |

```bash
source .venv/bin/activate
uv pip install "cocotb>=1.9,<2"      # Verilator 5.020 de Ubuntu 24.04 (cocotb 2.x pide >= 5.036)
make -C verif/cvxif/alu                       # N_RANDOM=200000 para una pasada larga
make -C verif/cvxif/copro                     # usa `bender path cva6` para el decodificador
```

Para comprobar que el banco detecta errores se metieron fallos a propósito en el RTL:
- quitar el `-1` del redondeo: falla `requant` (45 de 2000 vectores en el rango de la red);
- multiplicar las activaciones con signo: falla `dot8`.
