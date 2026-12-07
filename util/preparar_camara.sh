#!/usr/bin/env bash
# VL53L5CX en PMOD JB, ArduCAM Mini 5MP Plus en PMOD JC; genera el bitstream de Cheshire (Genesys 2).
# Uso: bash preparar_camara.sh [ruta_del_repo]
set -euo pipefail

REPO="${1:-$HOME/JoboscanLabs/cheshire-ov5642}"
HERE="$(cd "$(dirname "$0")" && pwd)"
PATCH="$HERE/arducam-top.patch"
cd "$REPO"

echo "== 1. Aplicando el parche del top (puertos cam_*, I2C duplicado y CS1) =="
if grep -q "cam_scl_io" target/xilinx/src/cheshire_top_xilinx.sv; then
    echo "   Ya aplicado, lo salto."
elif grep -q "USE_ARDUCAM" target/xilinx/src/phy_definitions.svh; then
    echo "   Hay una version anterior del parche: revierte con 'git checkout target/xilinx/src' y relanza."; exit 1
else
    git apply --3way "$PATCH"
    echo "   Parche aplicado."
fi

echo "== 2. Restricciones: VL53L5CX en JB, camara en JC =="
XDC=target/xilinx/constraints/genesys2.xdc
[ -f "$XDC.bak" ] || cp "$XDC" "$XDC.bak"
cp "$HERE/genesys2.xdc" "$XDC"
echo "   genesys2.xdc sustituido (copia anterior en genesys2.xdc.bak)"
for p in "V29.*i2c_scl_io" "V30.*i2c_sda_io" "AC26.*cam_scl_io" "AJ27.*cam_sda_io" "AD26.*cam_cs_n" "AG30.*cam_mosi" "AK30.*cam_miso" "AK28.*cam_sck"; do
    grep -Eq "^[^#]*PACKAGE_PIN $p" "$XDC" || { echo "   FALTA en $XDC: $p"; exit 1; }
done
dups=$(grep -Eo "^[^#]*PACKAGE_PIN [A-Z]+[0-9]+" "$XDC" | awk '{print $NF}' | sort | uniq -d)
[ -z "$dups" ] || { echo "   Pines duplicados en el XDC: $dups"; exit 1; }
echo "   JB1/JB2 = I2C del VL53L5CX; JC1/JC2 = I2C y JC7..JC10 = SPI de la camara. Sin duplicados."

echo "== 3. Entorno de Vivado =="
if ! command -v vivado >/dev/null; then
    for s in /tools/Xilinx/2025.1/Vivado/settings64.sh /tools/Xilinx/Vivado/2025.1/settings64.sh \
             /opt/Xilinx/2025.1/Vivado/settings64.sh /opt/Xilinx/Vivado/2025.1/settings64.sh; do
        [ -f "$s" ] && { set +u; source "$s"; set -u; break; }
    done
fi
command -v vivado >/dev/null || { echo "   No encuentro vivado. Haz 'source .../settings64.sh' y relanza."; exit 1; }
echo "   $(command -v vivado)"

echo "== 4. Sintesis e implementacion (30-60 min) =="
make chs-xilinx-genesys2 VIVADO=vivado 2>&1 | tee build_camara.log

echo "== 5. Comprobaciones =="
LOG=target/xilinx/build/cheshire.genesys2.log
if grep -q "No ports matched 'cam_" "$LOG" 2>/dev/null; then
    echo "   AVISO: Vivado no encontro los puertos cam_*. El bitstream NO lleva la camara."
else
    echo "   Puertos cam_* encontrados por Vivado."
fi
grep -rh -A6 "Design Timing Summary" target/xilinx/build/genesys2.cheshire/reports.impl/ 2>/dev/null | head -12 || true
echo "   Bitstream(s):"
find target/xilinx -name "*.bit" -newer "$PATCH" -printf "   %p\n"
