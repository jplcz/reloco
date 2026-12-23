# SPDX-FileCopyrightText: 2026 Jarosław Pelczar
#
# SPDX-License-Identifier: BSD-2-Clause
#
# The reloco-tidy image: Ubuntu 26.04 with Clang, clang-tidy and lld from apt.llvm.org (CLANG_VERSION), CMake,
# Ninja, Git and Python, and the plugin built from this checkout. Downstream projects run their strict tidy jobs
# in it (RELOCO_TIDY_PLUGIN names the plugin). .github/workflows/tidy-image.yml builds it, runs the spec suite in it
# and pushes it to GHCR as ghcr.io/<owner>/reloco/tidy.
#
# The build context is reloco-tidy/:
#   docker build -f ci/tidy.Dockerfile -t reloco-tidy reloco-tidy
#
# PACKAGES_EPOCH (the workflow passes the ISO week) is part of the package layer, so a cached build still installs
# the week's Clang nightly.

FROM ubuntu:26.04
ARG CLANG_VERSION=24
ARG PACKAGES_EPOCH=unset
ENV CLANG_VERSION=${CLANG_VERSION} DEBIAN_FRONTEND=noninteractive
RUN echo "packages: ${PACKAGES_EPOCH}" \
    && apt-get update -q \
    && apt-get install -y -q --no-install-recommends ca-certificates git cmake ninja-build python3 binutils file \
       g++ make wget gnupg lsb-release software-properties-common \
    && wget -q -O /tmp/llvm.sh https://apt.llvm.org/llvm.sh \
    && bash /tmp/llvm.sh "${CLANG_VERSION}" \
    && rm -f /tmp/llvm.sh \
    && apt-get install -y -q --no-install-recommends "clang-${CLANG_VERSION}" "lld-${CLANG_VERSION}" \
       "llvm-${CLANG_VERSION}" "clang-tidy-${CLANG_VERSION}" "libclang-${CLANG_VERSION}-dev" \
       "llvm-${CLANG_VERSION}-dev" "libclang-rt-${CLANG_VERSION}-dev" \
    && rm -rf /var/lib/apt/lists/*
# The spec runner confirms bad cases with the sanitizer runtimes (libclang-rt); the plugin builds against the dev
# packages.
COPY . /opt/reloco-tidy/src
RUN cmake -S /opt/reloco-tidy/src -B /opt/reloco-tidy/build -G Ninja -DCMAKE_BUILD_TYPE=Release \
          "-DCMAKE_CXX_COMPILER=clang++-${CLANG_VERSION}" "-DRELOCO_TIDY_LLVM_VERSION=${CLANG_VERSION}" \
    && cmake --build /opt/reloco-tidy/build \
    && install -D -m 0644 /opt/reloco-tidy/build/libreloco-tidy.so /opt/reloco-tidy/libreloco-tidy.so \
    && rm -rf /opt/reloco-tidy/src /opt/reloco-tidy/build
ENV RELOCO_TIDY_PLUGIN=/opt/reloco-tidy/libreloco-tidy.so
