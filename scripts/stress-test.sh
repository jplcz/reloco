#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Jarosław Pelczar
#
# SPDX-License-Identifier: BSD-2-Clause

# Repeats some tests of a GoogleTest program for a while, in several processes at once, to catch what fails rarely.
#
# usage: stress-test.sh PROGRAM FILTER SECONDS PROCESSES LOG_DIR
#
# Each process repeats until its first failure. Prints the end of what the failed ones wrote, and fails if any did.

set -uo pipefail

if (($# != 5)); then
  printf 'usage: %s PROGRAM FILTER SECONDS PROCESSES LOG_DIR\n' "$0" >&2
  exit 2
fi
readonly program="$1" filter="$2" seconds="$3" processes="$4" logs="$5"

mkdir -p "${logs}" || exit 2
readonly tests="$("${program}" --gtest_list_tests --gtest_filter="${filter}")"
if ! grep -q '^  ' <<<"${tests}"; then
  printf 'no test matches %s\n' "${filter}" >&2
  exit 2
fi

# A crash has to end the process, rather than be caught by GoogleTest, for Windows to write a dump.
repeat() {
  local -r log="${logs}/$1.log" end=$((SECONDS + seconds))
  local runs=0 status
  while ((SECONDS < end)); do
    "${program}" --gtest_filter="${filter}" --gtest_catch_exceptions=0 >"${log}" 2>&1
    status=$?
    runs=$((runs + 1))
    if ((status != 0)); then
      printf 'process %s: run %d failed with status %d\n' "$1" "${runs}" "${status}"
      return 1
    fi
  done
  printf 'process %s: %d runs passed\n' "$1" "${runs}"
  rm -f "${log}"
}

pids=()
for ((i = 1; i <= processes; ++i)); do
  repeat "${i}" &
  pids+=("$!")
done
failed=()
for ((i = 1; i <= processes; ++i)); do
  wait "${pids[i - 1]}" || failed+=("${i}")
done

for i in ${failed[@]+"${failed[@]}"}; do
  printf '\n==> the end of the log of process %s\n' "${i}"
  tail -n 150 "${logs}/${i}.log"
done
((${#failed[@]} == 0))
