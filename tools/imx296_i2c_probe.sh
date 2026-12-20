#!/usr/bin/env bash
# Probe the IMX296 sensors over I2C from userspace, with no driver or
# device-tree overlay. Needs i2c-tools and libgpiod v1 tools, and membership
# of the i2c and gpio groups (no root).
#
# Usage: tools/imx296_i2c_probe.sh [--bus N]
#
# For each CSI port it selects the carrier's I2C mux (AON GPIO PCC.07,
# gpiochip1 line 19), holds the port's enable (CAM0 PJ.04 = gpiochip0 line 62,
# CAM1 PAG.04 = line 160) high, and then:
#   - lists responding addresses (i2cdetect -r),
#   - takes the sensor out of standby, reads SENSOR_INFO (0x3148) and the
#     temperature (TMDCTRL 0x301d / TMDOUT 0x301e), and returns it to standby,
#   - reports whether the EEPROM at 0x50 is blank.
# Line numbers come from NVIDIA's stock overlay
# tegra234-p3767-camera-p3768-imx219-dual.dtbo (Orin Nano dev kit, P3768).
# Each line is returned to an input when the probe finishes.
set -euo pipefail

bus=2   # cam_i2c = i2c@3180000 on L4T R39.2.2
[[ "${1:-}" == "--bus" ]] && bus="$2"

hold_pids=()
hold() {  # chip line value...
  gpioset --mode=signal "$@" & hold_pids+=($!)
}
release() {
  kill "${hold_pids[@]}" 2>/dev/null || true
  wait "${hold_pids[@]}" 2>/dev/null || true
  hold_pids=()
  gpioget gpiochip0 62 160 >/dev/null; gpioget gpiochip1 19 >/dev/null  # back to inputs
}
trap release EXIT

reg16() { i2ctransfer -y "$bus" w2@0x1a "$1" "$2" r2; }
wreg() { i2ctransfer -y "$bus" w3@0x1a "$1" "$2" "$3"; }

for port in 0 1; do
  enable=$([[ $port == 0 ]] && echo 62 || echo 160)
  hold gpiochip1 19=$port
  hold gpiochip0 $enable=1
  sleep 0.3
  echo "== CAM$port (mux $port, enable line $enable)"
  echo -n "  addresses:"
  i2cdetect -y -r "$bus" | tail -n +2 | cut -c5- | tr -s ' ' '\n' | grep -v -e '^--$' -e '^$' | sed 's/^/ 0x/' | tr -d '\n'
  echo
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
  release
done
