# 0003. Stand-in conftest.h, checked before every build

- **Status:** Accepted
- **Date:** 2026-12-20 (pre-build check added 2026-12-21)

## Context

NVIDIA's `camera_common.h` and `mc_common.h` include `nvidia/conftest.h`,
which is generated during NVIDIA's own build and not shipped by JetPack, so a
tegracam module does not compile without it. Only two macros are used, and
both change struct layouts (`camera_common_data`, `mc_common`) shared with
the prebuilt `tegra-camera.ko`. A wrong value compiles and links cleanly and
then corrupts memory at runtime.

- `NV_TEGRA_PMC_IO_PAD_POWER_ENABLE_PRESENT` must be defined: NVIDIA's header
  tags it "Linux v7.0", but this 6.8 kernel already has the new PMC API and
  `tegra-camera.ko` imports `devm_tegra_pmc_get`.
- `NV_V4L2_ASYNC_CONNECTION_STRUCT_PRESENT` must be defined (Linux >= 6.5).

## Decision

Ship a hand-written stand-in, `kernel/include/nvidia/conftest.h`, defining
both macros for L4T R39.2.2 / kernel 6.8.12-tegra, with the re-check commands
in the file. Before every DKMS build, `kernel/dkms-prebuild.sh` verifies both
assumptions against the target kernel (`nm -u` of `tegra-camera.ko` for
`devm_tegra_pmc_get`; `struct v4l2_async_connection {` in the kernel headers)
and that the headers, `Module.symvers` and NVIDIA's camera headers exist. On
any failure it exits 77, which makes DKMS skip rather than fail the build.
`install.sh` runs the same check before touching `/boot`.

## Consequences

- After a JetPack update that changes either assumption, the module is not
  built and the cameras are unavailable until `conftest.h` is updated by
  hand; the journal names the failed check. This is preferred to a module
  that corrupts memory.
- The check only covers the two macros. A module built against stale NVIDIA
  symbols is refused at load time by `CONFIG_MODVERSIONS` (per
  [install.md](../install.md#kernel-and-jetpack-updates)).
- Only an uncompressed `tegra-camera.ko` can be checked; anything else skips.

## Evidence

- Commits `08f5e0b` (stand-in, test module built and matched vermagic),
  `4ddeaeb` (pre-build check).
- [Learnings: Board and device tree](../learnings.md#board-and-device-tree).
- [`kernel/include/nvidia/conftest.h`](../../kernel/include/nvidia/conftest.h),
  [`kernel/dkms-prebuild.sh`](../../kernel/dkms-prebuild.sh),
  [install.md: Kernel and JetPack updates](../install.md#kernel-and-jetpack-updates).
- Related: [0001](0001-plug-into-tegra-camera-via-tegracam.md),
  [0005](0005-dkms-autoinstall-off-boot-rebuild.md).
