# 0016. Licensing split: GPL-2.0 kernel side, MIT elsewhere, dual-licensed shared headers

- **Status:** Accepted
- **Date:** 2026-12-20

## Context

The kernel driver derives from GPL-2.0 code: NVIDIA's `nv_imx219.c` [R19] and
mainline `imx296.c` [R1]; the init table is copied from mainline. The
overlay is derived from NVIDIA's dual IMX219 overlay [R8]. The userspace
code is new or copied from the MIT realsense repo [R14]. The timing
arithmetic is needed both in the kernel and in userspace.

## Decision

As the SPDX headers stand:

- **GPL-2.0-only:** `kernel/nv_imx296.c`, `kernel/imx296_mode_tbls.h`,
  `kernel/Makefile`, `kernel/dkms.conf`, `kernel/dkms-prebuild.sh`, and
  `dt/tegra234-p3767-camera-p3768-imx296-dual.dts`.
- **GPL-2.0 OR MIT:** `kernel/imx296_timing.h` (so userspace can include it)
  and `kernel/include/nvidia/conftest.h`.
- **MIT** (top-level `LICENSE`): everything else, including `src/`, `tools/`,
  `tests/`, `setup/` (the install script, `nv_imx296-dkms-sync` and its
  service) and `dt/build.sh`.

## Consequences

- The module declares `MODULE_LICENSE("GPL v2")` and can use GPL-only kernel
  symbols; userspace stays MIT.
- `imx296_timing.h` must stay integer-only and dependency-free so both
  sides can share it.
- **Inconsistency to fix:** the README's License section says MIT for
  everything except `kernel/`, but the overlay source
  `dt/tegra234-p3767-camera-p3768-imx296-dual.dts` declares GPL-2.0-only.
  The README should name it.
- The copied realsense files ([0014](0014-copy-realsense-code-with-attribution.md))
  state "MIT licence" in a header comment rather than an SPDX line.

## Evidence

- Commits `8a62e0f` (MIT licence, dual-licensed timing header), `ba460a2`
  (driver and overlay), `08f5e0b` (`conftest.h`).
- [README: License](../../README.md#license),
  [Provenance](../../README.md#provenance).
- [`LICENSE`](../../LICENSE), SPDX lines in each file.
- [R1], [R8], [R14], [R19]: [Resources](../../README.md#resources).
