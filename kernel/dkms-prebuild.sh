#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
#
# DKMS PRE_BUILD check for nv_imx296: confirm the target kernel has what the
# build needs and still matches include/nvidia/conftest.h. Exit 77 tells
# DKMS to skip the build (not fail it). Also usable by hand:
#   kernel/dkms-prebuild.sh [kernel-version]
set -u

k=${1:-$(uname -r)}
nv_oot=${NV_OOT:-/usr/src/nvidia/nvidia-public}

skip() {
	echo "nv_imx296: not building for $k: $*" >&2
	echo "nv_imx296: see docs/install.md, 'Kernel and JetPack updates'" >&2
	exit 77
}

kdir=/lib/modules/$k/build
[ -d "$kdir/include" ] || skip "no kernel headers in $kdir"
[ -f "$nv_oot/Module.symvers" ] || skip "no $nv_oot/Module.symvers (nvidia-l4t-kernel-oot-headers)"
[ -f "$nv_oot/include/media/tegracam_core.h" ] || skip "no NVIDIA camera headers in $nv_oot/include"

tc=$(modinfo -k "$k" -n tegra-camera 2>/dev/null) || skip "no tegra-camera module for $k"
case $tc in
*.ko) ;;
*) skip "tegra-camera is $tc; only an uncompressed .ko can be checked" ;;
esac

# The two conftest.h macros change struct layouts shared with NVIDIA's
# prebuilt tegra-camera.ko; a wrong value compiles, links and then corrupts
# memory. Both are defined in include/nvidia/conftest.h, so both must hold.
nm -u "$tc" | grep -qw devm_tegra_pmc_get ||
	skip "tegra-camera.ko no longer imports devm_tegra_pmc_get (conftest.h NV_TEGRA_PMC_IO_PAD_POWER_ENABLE_PRESENT)"
grep -q 'struct v4l2_async_connection {' "$kdir/include/media/v4l2-async.h" ||
	skip "no struct v4l2_async_connection in the kernel headers (conftest.h NV_V4L2_ASYNC_CONNECTION_STRUCT_PRESENT)"

echo "nv_imx296: pre-build checks passed for $k"
exit 0
