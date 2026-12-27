#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
#
# SPDX-License-Identifier: BSD-2-Clause
#
# Builds the libFuzzer harnesses (fuzz/) with Clang, ASan and UBSan, then fuzzes each one in parallel.
#
#   scripts/run-fuzzers.sh [build dir] [seconds per harness] [harness...]
#
# Environment: CXX (default clang++), JPLCZ_RELOCO_FUZZ_JOBS (harnesses run at once, default: all),
# JPLCZ_RELOCO_FUZZ_WORK (where corpora, logs and crash files go, default <build dir>/fuzz-work).
# Each harness starts from a copy of its seed corpus, so fuzz/corpus is never modified; copy anything worth keeping
# (crash reproducers above all) into fuzz/corpus/<harness>/ yourself. Exits non-zero if any harness found a crash.

set -euo pipefail

readonly script_dir="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
readonly source_dir="$(cd -- "${script_dir}/.." && pwd)"
build_dir="${1:-${source_dir}/build-fuzz}"
mkdir -p "${build_dir}"
build_dir="$(cd -- "${build_dir}" && pwd)" # absolute: each harness runs from its own work directory
readonly build_dir
readonly seconds="${2:-60}"
shift $(($# >= 2 ? 2 : $#))
readonly compiler="${CXX:-clang++}"
readonly work_dir="${JPLCZ_RELOCO_FUZZ_WORK:-${build_dir}/fuzz-work}"

all_harnesses=(fuzz_inflate fuzz_lz4 fuzz_data_stream fuzz_json_value fuzz_json_value_float fuzz_text_codecs
  fuzz_byte_cursor fuzz_maps fuzz_sequences fuzz_checksums fuzz_allocators fuzz_json_serialize
  fuzz_json_serialize_float fuzz_numbers fuzz_strings fuzz_sets fuzz_collections fuzz_intrusive fuzz_lists fuzz_time
  fuzz_reactor fuzz_secure fuzz_shared fuzz_owners fuzz_bytes fuzz_rings fuzz_mpmc fuzz_spsc fuzz_c_lists
  fuzz_toml fuzz_url fuzz_deflate fuzz_net_address fuzz_path fuzz_framing fuzz_http fuzz_websocket
  fuzz_cobs fuzz_flash_store fuzz_error_codes fuzz_serial_link fuzz_dns fuzz_mqtt
  fuzz_coap fuzz_fieldbus fuzz_protobuf fuzz_zstd fuzz_x509 fuzz_sntp)
if (($# > 0)); then
  harnesses=("$@")
else
  harnesses=("${all_harnesses[@]}")
fi
readonly jobs="${JPLCZ_RELOCO_FUZZ_JOBS:-${#harnesses[@]}}"

cmake \
  -S "${source_dir}" \
  -B "${build_dir}" \
  -G Ninja \
  -DCMAKE_BUILD_TYPE=RelWithDebInfo \
  "-DCMAKE_CXX_COMPILER=${compiler}" \
  -DJPLCZ_RELOCO_BUILD_FUZZERS=ON \
  -DJPLCZ_RELOCO_FUZZ_ENGINE=libfuzzer \
  -DJPLCZ_RELOCO_BUILD_TESTS=OFF \
  -DJPLCZ_RELOCO_BUILD_DEMOS=OFF \
  -DJPLCZ_RELOCO_BUILD_HEADER_CHECKS=OFF
cmake --build "${build_dir}" --target jplcz_reloco_fuzzers

corpus_of() {
  case "$1" in
  fuzz_json_value_float) echo fuzz_json_value ;;
  fuzz_json_serialize_float) echo fuzz_json_serialize ;;
  *) echo "$1" ;;
  esac
}

dict_of() {
  case "$1" in
  fuzz_data_stream | fuzz_json_value | fuzz_json_value_float | fuzz_json_serialize | fuzz_json_serialize_float) echo "-dict=${source_dir}/fuzz/dict/json.dict" ;;
  fuzz_toml) echo "-dict=${source_dir}/fuzz/dict/toml.dict" ;;
  fuzz_http) echo "-dict=${source_dir}/fuzz/dict/http.dict" ;;
  esac
}

run_one() {
  local name="$1"
  local dir="${work_dir}/${name}"
  rm -rf "${dir}"
  mkdir -p "${dir}/corpus"
  cp "${source_dir}/fuzz/corpus/$(corpus_of "${name}")"/* "${dir}/corpus/"
  local dict
  dict="$(dict_of "${name}")"
  # shellcheck disable=SC2086 # dict is empty or one argument
  (cd "${dir}" && "${build_dir}/fuzz/${name}" -max_total_time="${seconds}" -max_len=4096 -timeout=10 \
    -rss_limit_mb=2048 -print_final_stats=1 ${dict} corpus >log.txt 2>&1)
}

failed=()
running=0
declare -A pids=()
for name in "${harnesses[@]}"; do
  run_one "${name}" &
  pids["${name}"]=$!
  running=$((running + 1))
  if ((running >= jobs)); then
    wait -n || true
    running=$((running - 1))
  fi
done
for name in "${!pids[@]}"; do
  if ! wait "${pids[${name}]}"; then
    failed+=("${name}")
  fi
done

for name in "${harnesses[@]}"; do
  dir="${work_dir}/${name}"
  if compgen -G "${dir}/crash-*" >/dev/null || compgen -G "${dir}/leak-*" >/dev/null ||
    compgen -G "${dir}/timeout-*" >/dev/null || compgen -G "${dir}/oom-*" >/dev/null; then
    [[ " ${failed[*]} " == *" ${name} "* ]] || failed+=("${name}")
  fi
  echo "${name}: $(grep -E '^Done [0-9]+ runs' "${dir}/log.txt" || echo 'stopped early') (log: ${dir}/log.txt)"
done

if ((${#failed[@]} > 0)); then
  echo "Failed: ${failed[*]}" >&2
  for name in "${failed[@]}"; do
    echo "== ${name}" >&2
    grep -E 'invariant failed|ERROR: |SUMMARY' "${work_dir}/${name}/log.txt" | head -5 >&2 || true
    ls "${work_dir}/${name}" | grep -E '^(crash|leak|timeout|oom)-' >&2 || true
  done
  exit 1
fi
