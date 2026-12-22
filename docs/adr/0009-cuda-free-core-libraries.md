# 0009. CUDA-free core and device libraries, enforced at configure time

- **Status:** Accepted
- **Date:** 2026-12-20

## Context

The library is used from CPU-only programs and from CUDA programs. Inherited
from the realsense repo [R14] is the invariant that core and device libraries
build, link and run with no CUDA toolkit or NVIDIA driver present, with GPU
support in a separate optional module.

## Decision

- CUDA code lives only in `src/jetson_imx296/gpu/` (`jetson_imx296_gpu`), which depends on
  `jetson_imx296_core` only. Nothing in `JETSON_IMX296_CUDA_FREE_LIBRARIES` (`jetson_imx296_core`, `imx296`)
  may depend on it.
- At configure time, CMake walks the link graph of every library in that list
  and fails on anything matching `cuda|cudart|nvrtc|cublas|npp` or any `.cu`
  source.
- At test time, `tests/check_cuda_free.sh` (`invariant_cuda_free_libraries`)
  checks the sources under `src/` outside `src/jetson_imx296/gpu/` for CUDA headers and
  calls, and the compiled libraries for undefined CUDA symbols.
- `-DJETSON_IMX296_WITH_CUDA=OFF` must build every CUDA-free library and tool. GPU
  access goes through the `BufferAllocator` interface in `jetson_imx296_core`
  ([0008](0008-userptr-into-host-memory.md)).

## Consequences

- `libimx296` can be used on a machine without CUDA, and a CUDA dependency
  cannot creep in unnoticed.
- Tools that use CUDA (`imx296_stream --cuda`) need a compile-time switch
  (`JETSON_IMX296_HAVE_CUDA`) and a no-CUDA fallback.
- New libraries must be added to `JETSON_IMX296_CUDA_FREE_LIBRARIES` by hand to be
  covered.

## Evidence

- Commit `8a62e0f` (scaffolding with the invariant checks).
- Verified 2026-12-21 (README): with `-DJETSON_IMX296_WITH_CUDA=OFF` every tool builds
  with no warnings, none links a CUDA or NVIDIA library (`ldd`), all 9 tests
  pass, and `imx296_stream --cuda` exits with status 2.
- [README: Design invariants](../../README.md#design-invariants).
- [`CMakeLists.txt`](../../CMakeLists.txt),
  [`tests/check_cuda_free.sh`](../../tests/check_cuda_free.sh).
- [R14]: [Resources](../../README.md#resources).
