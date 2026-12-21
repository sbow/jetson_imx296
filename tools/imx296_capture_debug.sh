#!/bin/bash
# SPDX-License-Identifier: MIT
# Capture debug: enable NVIDIA RTCPU/VI tracing, attempt a short capture on one
# camera, and save the trace plus the kernel log to a file.
#
# usage: sudo tools/imx296_capture_debug.sh /dev/videoN [outfile]
#
# The video node is required: node numbers change between boots, so find the
# camera first (build/imx296_info, or the "vi-output, nv_imx296" names in
# /sys/class/video4linux/*/name). Side effects, left in place afterwards:
# the trace buffer is resized and cleared, the rtcpu/VI/NVCSI trace events
# stay enabled (tracing itself is switched off again), and the camera RTCPU
# log level is raised. The kernel log is not cleared; only lines added during
# the capture are saved.
set -u
[ $# -ge 1 ] || { sed -n '6,14p' "$0" >&2; exit 2; }
dev=$1
out=${2:-imx296_capture_debug.txt}
[ "$(id -u)" = 0 ] || { echo "run with sudo" >&2; exit 1; }
log=$(mktemp) || exit 1
trap 'rm -f "$log"' EXIT

T=/sys/kernel/debug/tracing
[ -d $T/events ] || T=/sys/kernel/tracing
[ -d $T/events ] || mount -t tracefs nodev /sys/kernel/tracing 2>/dev/null

echo 0 > $T/tracing_on
echo 32768 > $T/buffer_size_kb
for e in tegra_rtcpu freertos camera_common vi_capture nvcsi; do
    [ -e $T/events/$e/enable ] && echo 1 > $T/events/$e/enable
done
[ -e /sys/kernel/debug/camrtc/log-level ] && echo 2 > /sys/kernel/debug/camrtc/log-level
echo > $T/trace
klines=$(dmesg | wc -l)
echo 1 > $T/tracing_on

timeout 6 v4l2-ctl -d "$dev" \
    --set-fmt-video=width=1456,height=1088,pixelformat=RG10 \
    --set-ctrl bypass_mode=0,frame_rate=60000000,exposure=10000 \
    --stream-mmap --stream-count=10 --stream-to=/dev/null --verbose > "$log" 2>&1
rc=$?

echo 0 > $T/tracing_on
{
    echo "### device $dev  v4l2-ctl rc=$rc"
    echo "### v4l2-ctl";  cat "$log"
    echo "### dmesg (lines added during the capture)"; dmesg | tail -n +"$((klines + 1))"
    echo "### events";    find "$T/events" -mindepth 1 -maxdepth 1 -printf '%f\n' | grep -i -E 'rtcpu|freertos|camera|vi|csi'
    echo "### trace";     cat $T/trace
} > "$out"
chmod a+r "$out"
echo "wrote $out ($(wc -l < "$out") lines)"
