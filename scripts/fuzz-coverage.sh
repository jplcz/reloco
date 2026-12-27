#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
#
# SPDX-License-Identifier: BSD-2-Clause
#
# Measures which lines and branches of include/reloco the fuzz corpora reach: builds the harnesses (fuzz/) with
# Clang source-based coverage and the standalone engine, replays each corpus once, and writes a per-file summary and
# an HTML report.
#
#   scripts/fuzz-coverage.sh [build dir] [harness...]
#
# Environment:
#   CXX                         Clang to build with (default clang++); llvm-profdata and llvm-cov of the same
#                               version are used (clang++-22 -> llvm-cov-22).
#   JPLCZ_RELOCO_FUZZ_CORPORA   Directories to replay besides fuzz/corpus, each holding one folder per harness, such
#                               as the fuzz-work folder scripts/run-fuzzers.sh leaves behind (colon-separated). A
#                               harness's folder there may hold its inputs directly or in a corpus/ subfolder.
#
# Output: <build dir>/coverage/summary.txt (per file) and <build dir>/coverage/html/index.html.

set -euo pipefail

readonly script_dir="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
readonly source_dir="$(cd -- "${script_dir}/.." && pwd)"
build_dir="${1:-${source_dir}/build-fuzz-coverage}"
mkdir -p "${build_dir}"
build_dir="$(cd -- "${build_dir}" && pwd)"
readonly build_dir
shift $(($# >= 1 ? 1 : 0))
readonly compiler="${CXX:-clang++}"

# clang++-22 -> -22, so the profile tools match the compiler's profile format.
suffix=""
if [[ "$(basename -- "${compiler}")" =~ (-[0-9]+)$ ]]; then
  suffix="${BASH_REMATCH[1]}"
fi
readonly profdata="llvm-profdata${suffix}"
readonly cov="llvm-cov${suffix}"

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

corpus_of() {
  case "$1" in
  fuzz_json_value_float) echo fuzz_json_value ;;
  fuzz_json_serialize_float) echo fuzz_json_serialize ;;
  *) echo "$1" ;;
  esac
}

readonly flags="-fprofile-instr-generate -fcoverage-mapping"
cmake \
  -S "${source_dir}" \
  -B "${build_dir}" \
  -G Ninja \
  -DCMAKE_BUILD_TYPE=Debug \
  "-DCMAKE_CXX_COMPILER=${compiler}" \
  "-DCMAKE_CXX_FLAGS=${flags}" \
  "-DCMAKE_EXE_LINKER_FLAGS=${flags}" \
  -DJPLCZ_RELOCO_BUILD_FUZZERS=ON \
  -DJPLCZ_RELOCO_FUZZ_ENGINE=standalone \
  -DJPLCZ_RELOCO_BUILD_TESTS=OFF \
  -DJPLCZ_RELOCO_BUILD_DEMOS=OFF \
  -DJPLCZ_RELOCO_BUILD_HEADER_CHECKS=OFF
cmake --build "${build_dir}" --target jplcz_reloco_fuzzers

readonly out="${build_dir}/coverage"
rm -rf "${out}"
mkdir -p "${out}/raw"

IFS=: read -r -a extra_roots <<<"${JPLCZ_RELOCO_FUZZ_CORPORA:-}"
objects=()
for name in "${harnesses[@]}"; do
  inputs=("${source_dir}/fuzz/corpus/$(corpus_of "${name}")")
  for root in "${extra_roots[@]}"; do
    for dir in "${root}/${name}/corpus" "${root}/${name}"; do
      if [[ -d "${dir}" ]]; then
        inputs+=("${dir}")
        break
      fi
    done
  done
  echo "${name}: replaying ${inputs[*]}"
  LLVM_PROFILE_FILE="${out}/raw/${name}.profraw" "${build_dir}/fuzz/${name}" "${inputs[@]}" >/dev/null
  objects+=(-object "${build_dir}/fuzz/${name}")
done

"${profdata}" merge -sparse "${out}"/raw/*.profraw -o "${out}/fuzz.profdata"
# Only the library: not the harnesses, tests or system headers.
readonly ignore='(/fuzz/|/tests/|^/usr/)'
"${cov}" report -instr-profile="${out}/fuzz.profdata" -ignore-filename-regex="${ignore}" \
  -show-branch-summary -use-color=false "${objects[@]:1}" >"${out}/summary.txt"
"${cov}" show -instr-profile="${out}/fuzz.profdata" -ignore-filename-regex="${ignore}" -format=html \
  -show-branches=count -show-line-counts-or-regions -output-dir="${out}/html" "${objects[@]:1}"

tail -n 1 "${out}/summary.txt"
echo "Per file: ${out}/summary.txt"
echo "Report:   ${out}/html/index.html"
