#!/usr/bin/env bash
# Copied from the realsense repo (commit 5c032ee). MIT licence. See README "Provenance".
# Enforces the design invariant from README "Design invariants": core and
# device libraries contain no CUDA. Run via ctest; also usable by hand:
#   tests/check_cuda_free.sh <repo_root> <lib.a>...
#
# Checks:
#  1. No CUDA headers, CUDA API calls or .cu files anywhere under src/ except
#     the directories allowed to use CUDA (src/jetson_imx296/gpu/).
#  2. No undefined (i.e. required-from-elsewhere) CUDA symbols in the compiled
#     CUDA-free libraries passed as arguments.
set -euo pipefail

root="$1"; shift
allowed_dirs=("src/jetson_imx296/gpu")   # Directories permitted to use CUDA.
fail=0

prune=()
for d in "${allowed_dirs[@]}"; do prune+=(-path "${root}/${d}" -prune -o); done

# 1. Sources.
cu_files=$(find "${root}/src" "${prune[@]}" -type f -name '*.cu' -print)
if [[ -n "${cu_files}" ]]; then
  echo "FAIL: .cu files outside ${allowed_dirs[*]}:"; echo "${cu_files}"; fail=1
fi
src_files=$(find "${root}/src" "${prune[@]}" -type f \
  \( -name '*.h' -o -name '*.cc' -o -name '*.cpp' -o -name '*.c' \) -print)
if [[ -n "${src_files}" ]]; then
  hits=$(grep -nE '#[[:space:]]*include[[:space:]]*[<"](jetson_imx296/gpu/|cuda|cuda_runtime|cublas|cufft|npp|nvrtc|thrust/|cub/)|\bcuda[A-Z][A-Za-z]*[[:space:]]*\(|__global__|__device__' \
         ${src_files} || true)
  if [[ -n "${hits}" ]]; then
    echo "FAIL: CUDA usage in CUDA-free sources:"; echo "${hits}"; fail=1
  fi
fi

# 2. Compiled libraries.
for lib in "$@"; do
  syms=$(nm -u --format=just-symbols "${lib}" 2>/dev/null |
         grep -iE '^_*cuda|cudart|nvrtc|cublas' || true)
  if [[ -n "${syms}" ]]; then
    echo "FAIL: $(basename "${lib}") needs CUDA symbols:"; echo "${syms}"; fail=1
  fi
done

if [[ ${fail} -eq 0 ]]; then
  echo "OK: no CUDA in CUDA-free sources or libraries ($# libraries checked)"
fi
exit ${fail}
