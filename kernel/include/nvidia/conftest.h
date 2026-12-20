/* SPDX-License-Identifier: GPL-2.0 OR MIT */
/* Stand-in for NVIDIA's build-generated conftest.h, for L4T R39.2.2 /
 * kernel 6.8.12-tegra. Values must match how NVIDIA built its own modules:
 *  - tegra-camera.ko imports devm_tegra_pmc_get -> PMC API with pmc argument.
 *  - struct v4l2_async_connection exists in this kernel (Linux >= 6.5). */
#define NV_TEGRA_PMC_IO_PAD_POWER_ENABLE_PRESENT
#define NV_V4L2_ASYNC_CONNECTION_STRUCT_PRESENT
/*
 * WARNING: these two macros change struct layouts (camera_common_data,
 * mc_common) shared with NVIDIA's prebuilt tegra-camera.ko. A wrong value
 * still compiles and links, then corrupts memory at runtime. Re-check both
 * after every JetPack update:
 *   nm -u $(modinfo -n tegra-camera) | grep devm_tegra_pmc_get   (PMC macro)
 *   grep 'struct v4l2_async_connection {' <kernel headers>/include/media/v4l2-async.h
 */
