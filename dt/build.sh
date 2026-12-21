#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
#
# Build the device-tree overlays in dt/ (cpp for the GPIO macros, then
# dtc -@ so the overlay keeps its symbols and fixups).
#
#   dt/build.sh            -> dt/*.dtbo next to each .dts
#
# Needs: cpp (gcc), dtc, and the kernel headers that JetPack installs (for
# dt-bindings/gpio/tegra234-gpio.h).
set -euo pipefail

here=$(cd "$(dirname "$0")" && pwd)
kver=${KVER:-$(uname -r)}
kinc=$(readlink -f "/lib/modules/$kver/build")/include
[ -f "$kinc/dt-bindings/gpio/tegra234-gpio.h" ] || {
	echo "missing $kinc/dt-bindings/gpio/tegra234-gpio.h (install kernel headers)" >&2
	exit 1
}

for src in "$here"/*.dts; do
	out=${src%.dts}.dtbo
	tmp=${src%.dts}.dts.tmp
	cpp -nostdinc -undef -x assembler-with-cpp -P -I "$kinc" "$src" -o "$tmp"
	dtc -@ -q -I dts -O dtb -o "$out" "$tmp"
	rm -f "$tmp"
	echo "built $out"
done
