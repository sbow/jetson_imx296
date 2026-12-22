#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
#
# Bootstrap from a clean clone: build the userspace libraries and tools into
# build/ and run the unit tests. Pass extra CMake options through, e.g.
#   ./init.sh -DJETSON_IMX296_WITH_CUDA=OFF
# The kernel module and device-tree overlay are built and installed separately;
# see docs/install.md.
set -euo pipefail
cd "$(dirname "${BASH_SOURCE[0]}")"

# JetPack puts nvcc in /usr/local/cuda/bin without adding it to PATH; without
# this, jetson_imx296_gpu would be silently skipped.
if ! command -v nvcc >/dev/null && [[ -x /usr/local/cuda/bin/nvcc ]]; then
  export PATH="/usr/local/cuda/bin:${PATH}"
  echo "nvcc not on PATH; using /usr/local/cuda/bin/nvcc"
fi

cmake -S . -B build "$@"
cmake --build build -j
# Tests include the design-invariant check (no CUDA in core/device libraries).
# Hardware tests (label "hw") are left out; run them with
#   ctest --test-dir build -L hw --output-on-failure
ctest --test-dir build --output-on-failure -LE hw
