#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
#
# Probe the IMX296 sensors over I2C from userspace, with no driver or
# device-tree overlay. Needs i2c-tools and libgpiod v1 tools, and membership
# of the i2c and gpio groups (no root).
#
# Usage: tools/imx296_i2c_probe.sh [--bus N]
#
# For each CSI port it selects the carrier's camera I2C mux and then:
#   - lists responding addresses (i2cdetect -r),
#   - takes the sensor out of standby, reads SENSOR_INFO (0x3148) and the
#     temperature (TMDCTRL 0x301d / TMDOUT 0x301e), and returns it to standby,
#   - reports whether the EEPROM at 0x50 is blank.
#
# The mux select is AON GPIO PCC.03 (low = CAM0, high = CAM1), from NVIDIA's
# stock overlay tegra234-p3767-camera-p3768-imx219-dual.dtbo, where it is
# <&gpio_aon 0x13>. Device-tree GPIO numbers on Tegra234 are port*8+pin, but
# libgpiod line offsets are packed (only existing pins), so the two differ:
# DT 0x13 = PCC.03 = gpiochip1 line 15, not line 19. Lines are therefore
# looked up by name with gpiofind. The boot firmware already configures
# PCC.03 as an output driven low, and the per-port enables (CAM0 PH.06,
# CAM1 PAC.00) as outputs; this script touches only the mux select and
# leaves it as it found it: output, low.
set -euo pipefail

bus=2   # cam_i2c = i2c@3180000 on L4T R39.2.2
[[ "${1:-}" == "--bus" ]] && bus="$2"

mux=$(gpiofind PCC.03) || { echo "GPIO line PCC.03 not found" >&2; exit 1; }

hold_pid=""
select_port() {  # 0 = CAM0, 1 = CAM1
  release
  gpioset --mode=signal "$mux=$1" & hold_pid=$!
  sleep 0.3
}
release() {
  if [[ -n "$hold_pid" ]]; then
    kill "$hold_pid" 2>/dev/null || true
    wait "$hold_pid" 2>/dev/null || true
    hold_pid=""
  fi
}
restore() {  # boot state: output, low (CAM0 selected)
  release
  gpioset --mode=time --usec=1000 "$mux=0"
}
trap restore EXIT

reg16() { i2ctransfer -y "$bus" w2@0x1a "$1" "$2" r2; }
wreg() { i2ctransfer -y "$bus" w3@0x1a "$1" "$2" "$3"; }

for port in 0 1; do
  select_port $port
  echo "== CAM$port (mux select PCC.03 = $port)"
  addrs=$(i2cdetect -y -r "$bus" | tail -n +2 | cut -c5- | tr -s ' ' '\n' |
          { grep -v -e '^--$' -e '^$' || true; } | sed 's/^/0x/' | tr '\n' ' ')
  echo "  addresses: ${addrs:-none}"
  if [[ " $addrs" != *" 0x1a "* ]]; then
    echo "  no sensor at 0x1a on this port"
    continue
  fi
  wreg 0x30 0x00 0x00; sleep 0.005                       # CTRL00: leave standby
  read -r lo hi < <(reg16 0x31 0x48)
  info=$(( (hi << 8) | lo ))
  model=$(( (info >> 6) & 0x1ff ))
  kind=$([[ $(( info & 0x8000 )) != 0 ]] && echo "LL (mono)" || echo "LQ (colour)")
  printf '  SENSOR_INFO 0x%04x: IMX%d%s\n' "$info" "$model" " $kind"
  wreg 0x30 0x1d 0x01                                    # latch temperature
  read -r lo hi < <(reg16 0x30 0x1e)
  wreg 0x30 0x1d 0x00
  tmd=$(( ((hi << 8) | lo) & 0x3ff ))
  awk -v t="$tmd" 'BEGIN { printf "  temperature: TMDOUT %d -> %.1f C\n", t, 246.312 - 0.304 * t }'
  wreg 0x30 0x00 0x01                                    # back to standby
  blank=$(i2cdump -y -r 0x00-0xff "$bus" 0x50 b 2>/dev/null | tail -n +2 |
          cut -c5-52 | tr -s ' ' '\n' | { grep -v -e '^ff$' -e '^$' || true; } | wc -l)
  echo "  EEPROM 0x50: $([[ $blank == 0 ]] && echo blank || echo "$blank non-0xff bytes")"
done
