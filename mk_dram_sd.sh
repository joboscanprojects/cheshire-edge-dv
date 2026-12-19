#!/usr/bin/env bash
# Copyright 2026 Joboscan Projects SL
# SPDX-License-Identifier: Apache-2.0
#
# Imagen de SD para ejecutar una app de Cheshire desde DRAM (sin el limite de 64 KB de la SPM).
#
# Usa el mismo camino que linux.%.gpt.bin: el boot ROM carga el ZSL (zero-stage loader) en la
# SPM; el ZSL copia el device tree y el "firmware" a DRAM y salta al firmware. Aqui el firmware
# es nuestra app enlazada con sw/link/dram.ld en vez de OpenSBI + Linux.
#
#   ./mk_dram_sd.sh sw/tests/eyenet_app            -> sw/tests/eyenet_app.dram.gpt.bin
#   sudo dd if=sw/tests/eyenet_app.dram.gpt.bin of=/dev/sdb bs=1M conv=fsync status=progress
#
# Variables: BOARD (genesys2), CHS_SW_GCC_BINROOT (/opt/riscv64/bin)
set -euo pipefail

APP=${1:?"uso: $0 sw/tests/<app>   (sin extension)"}
APP=${APP%.c}
BOARD=${BOARD:-genesys2}
GCC=${CHS_SW_GCC_BINROOT:-/opt/riscv64/bin}
OUT=$APP.dram.gpt.bin
DTB=sw/boot/cheshire.$BOARD.dtb

cd "$(git rev-parse --show-toplevel 2>/dev/null || pwd)"
command -v sgdisk >/dev/null || { echo "falta sgdisk: sudo apt install gdisk"; exit 1; }

# Variables del Makefile de Cheshire (GUIDs de las particiones que busca el ZSL)
mkvar() { printf 'mkvar_print:\n\t@echo $(%s)\n' "$1" | make -s --no-print-directory -f Makefile -f - mkvar_print CHS_SW_GCC_BINROOT="$GCC"; }
ZSL_G=$(mkvar CHS_SW_ZSL_TGUID); DTB_G=$(mkvar CHS_SW_DTB_TGUID); FW_G=$(mkvar CHS_SW_FW_TGUID)
for g in "$ZSL_G" "$DTB_G" "$FW_G"; do [[ -n $g ]] || { echo "no encuentro los GUID en el Makefile"; exit 1; }; done

make sw/boot/zsl.rom.bin "$DTB" "$APP.dram.bin" CHS_SW_GCC_BINROOT="$GCC"

# Direccion a la que el ZSL copia el firmware: debe ser el ORIGIN de dram.ld (0x80000000)
grep -rhn "__BOOT_ZSL_FW\b" sw/include sw/link sw/boot 2>/dev/null | grep -v "load_part" | head -3 || true
"$GCC"/riscv64-unknown-elf-objdump -h "$APP.dram.elf" | awk '$2==".text"{print "  .text de la app en 0x"$4}'

SZ=$(stat --printf="%s" "$APP.dram.bin")
SECT=$(( (SZ + 511) / 512 ))
(( SECT <= 6144 )) || { echo "la app ($SZ B) no cabe en la particion de firmware (3 MB)"; exit 1; }

# La particion de firmware se ajusta al tamano de la app (+ margen): el ZSL copia la
# particion entera por SPI, y 3 MB fijos tardan bastante en cada arranque
FW_END=$(( 2048 + SECT + 7 ))

rm -f "$OUT"
truncate -s 8M "$OUT"
sgdisk --clear -g --set-alignment=1 \
    --new=1:64:96     --typecode=1:"$ZSL_G" \
    --new=2:128:159   --typecode=2:"$DTB_G" \
    --new=3:2048:$FW_END --typecode=3:"$FW_G" \
    "$OUT" > /dev/null
dd if=sw/boot/zsl.rom.bin of="$OUT" bs=512 seek=64   conv=notrunc status=none
dd if="$DTB"              of="$OUT" bs=512 seek=128  conv=notrunc status=none
dd if="$APP.dram.bin"     of="$OUT" bs=512 seek=2048 conv=notrunc status=none
echo "-> $OUT  (app $SZ bytes = $SECT sectores en DRAM; ZSL $(stat --printf=%s sw/boot/zsl.rom.bin) B, DTB $(stat --printf=%s "$DTB") B)"
