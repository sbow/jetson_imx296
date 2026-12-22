# Contributing

Issues and pull requests are welcome. This repo is driven by measurement on
real hardware, so the rules below are mostly about keeping the record honest
and the install safe.

## Reporting a problem

Use the bug-report issue template. It asks for the L4T release
(`cat /etc/nv_tegra_release`), the kernel (`uname -r`),
`dmesg | grep -i imx296`, `dkms status`, and the output of
`build/imx296_info`.

## Rules for changes

- **Install changes update the docs in the same commit.** Any change to the
  driver, overlay, `setup/` or the boot process updates `docs/install.md`
  (the current working method) and, if needed, the README quick start.
  Every boot change keeps a fallback: the stock `primary` boot entry is never
  modified.
- **Learnings are appended, not rewritten.** New findings go in
  `docs/learnings.md`, dated and tagged:
  - **[verified]**: seen on our hardware and cross-checked;
  - **[observed]**: seen on our hardware, not yet explained or repeated;
  - **[upstream]**: from mainline Linux, vendor documents or other published
    sources, not tested here;
  - **[open]**: an unanswered question.

  Correct or strike an old entry rather than deleting it silently. Cite
  sources as `[Rn]` from the README's Resources.
- **Decisions get an ADR.** A change that sets or reverses a design decision
  adds or supersedes a record in `docs/adr/` (see its README for the
  template).
- **Measurements go in the model.** Results go in
  `data/imx296/imx296_model.toml`, each tagged verified, observed, upstream
  or open, with the tool's report in `data/imx296/reports/`.
- **CUDA-free libraries stay CUDA-free.** `jetson_imx296_core` and `libimx296` must
  build and run without CUDA; CMake and `ctest` enforce it. CUDA code lives
  only in `src/jetson_imx296/gpu/`.
- **C++ names follow the Google style guide.** Everything is in namespace
  `jetson_imx296` (`jetson_imx296::imx296`, `jetson_imx296::gpu`, ...).
  Headers are included by their full path under `src/`, e.g.
  `#include "jetson_imx296/core/clock_sync.h"`, never with `..`, and their
  guards follow that path: `JETSON_IMX296_CORE_CLOCK_SYNC_H_`. This keeps
  the library usable next to others with their own `core/` directory.
- **Vendor documents are linked, not committed** (copyright).
- **Licences:** kernel code and the overlay are GPL-2.0-only, the rest MIT;
  every file has an SPDX line.

## Checks

Before sending a change, run what CI runs (`.github/workflows/ci.yml`), plus
the hardware test if you have the cameras:

    shellcheck -S warning setup/install.sh setup/nv_imx296-dkms-sync kernel/dkms-prebuild.sh dt/build.sh init.sh tools/*.sh tests/*.sh
    perl /lib/modules/$(uname -r)/build/scripts/checkpatch.pl --no-tree -f kernel/nv_imx296.c kernel/imx296_timing.h kernel/imx296_mode_tbls.h
    cmake -S . -B build -DCMAKE_CXX_FLAGS=-Werror && cmake --build build -j
    ctest --test-dir build -LE hw --output-on-failure
    ctest --test-dir build -L hw --output-on-failure    # needs both cameras

C++ follows `.clang-format` (Google-based, 100 columns) for new code; the
kernel driver follows the kernel's coding style (`checkpatch`).
