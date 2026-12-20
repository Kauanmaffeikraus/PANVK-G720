#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
# shellcheck source=../../scripts/common.sh
source "${SCRIPT_DIR}/../../scripts/common.sh"

load_profile "poco-x8-pro-g720"
NDK_HOME="$(resolve_ndk_home)"

CC="${NDK_HOME}/toolchains/llvm/prebuilt/linux-x86_64/bin/aarch64-linux-android${ANDROID_API_LEVEL}-clang"
OUT_DIR="${DIST_DIR}/kbase-probe"
mkdir -p "${OUT_DIR}"

log_info "Building kbase-probe for Android ${ANDROID_ARCH} (API ${ANDROID_API_LEVEL}, 16 KB aligned)..."
"${CC}" \
  -O2 -Wall -Wextra -Werror \
  -fPIE -pie \
  -Wl,-z,max-page-size=16384 \
  -Wl,--build-id=sha1 \
  -o "${OUT_DIR}/kbase-probe" \
  "${SCRIPT_DIR}/kbase_probe.c" \
  -ldl

sha256sum "${OUT_DIR}/kbase-probe" > "${OUT_DIR}/kbase-probe.sha256"
log_info "Built ${OUT_DIR}/kbase-probe ($(stat -c%s "${OUT_DIR}/kbase-probe") bytes)"
