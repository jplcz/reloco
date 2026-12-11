#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
#
# SPDX-License-Identifier: BSD-2-Clause

# Cross-compiles tests/shared_objects/ with MinGW-w64 into real Windows DLLs and runs them under Wine: the Windows
# counterpart of the Linux shared-object tests, for hosts without Windows.
#
# Environment: RELOCO_MINGW_CXX/RELOCO_MINGW_CC (default: the posix-thread
# x86_64 MinGW-w64 compilers), RELOCO_WINE (default: wine),
# RELOCO_MINGW_BUILD_DIR (default: build-mingw under the source tree).

set -uo pipefail

readonly script_dir="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
readonly source_dir="$(cd -- "${script_dir}/.." && pwd)"
readonly cxx="${RELOCO_MINGW_CXX:-x86_64-w64-mingw32-g++-posix}"
readonly cc="${RELOCO_MINGW_CC:-x86_64-w64-mingw32-gcc-posix}"
readonly wine="${RELOCO_WINE:-wine}"
readonly build_dir="${RELOCO_MINGW_BUILD_DIR:-${source_dir}/build-mingw}"

for tool in "${cxx}" "${cc}" "${wine}"; do
  if ! command -v "${tool}" >/dev/null 2>&1; then
    printf 'error: %s not found\n' "${tool}" >&2
    exit 1
  fi
done

# The MinGW runtime DLLs the test programs load, for Wine's search path.
runtime_dirs=()
for dll in libstdc++-6.dll libgcc_s_seh-1.dll libwinpthread-1.dll; do
  path="$("${cxx}" -print-file-name="${dll}")"
  if [[ "${path}" == */* && -f "${path}" ]]; then
    runtime_dirs+=("$(cd -- "$(dirname -- "${path}")" && pwd)")
  fi
done
wine_path="$(printf '%s;' "${runtime_dirs[@]}")"

cmake -S "${source_dir}" -B "${build_dir}" -G Ninja \
  -DCMAKE_SYSTEM_NAME=Windows \
  -DCMAKE_CXX_COMPILER="${cxx}" -DCMAKE_C_COMPILER="${cc}" \
  -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_GTEST_DISCOVER_TESTS_DISCOVERY_MODE=PRE_TEST \
  -Wno-dev >/dev/null || exit 1

# Not jplcz_reloco_slot_ownership_shared_tests: it links owner and consumer
# into one executable, which RELOCO_SHARED's dllimport cannot express on PE.
targets=(jplcz_reloco_shared_objects_thread_local_tests jplcz_reloco_shared_objects_pthread_tests)
cmake --build "${build_dir}" --target "${targets[@]}" || exit 1

failures=0
for target in "${targets[@]}"; do
  printf '==> %s\n' "${target}"
  if ! WINEDEBUG=-all WINEPATH="${wine_path}" "${wine}" "${build_dir}/${target}.exe" --gtest_brief=1; then
    failures=$((failures + 1))
  fi
done

if ((failures > 0)); then
  printf '%d Windows DLL test program(s) failed\n' "${failures}" >&2
  exit 1
fi
printf 'Windows DLL tests passed.\n'
