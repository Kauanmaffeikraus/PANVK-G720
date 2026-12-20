#!/usr/bin/env bash
set -euo pipefail

# shellcheck source=common.sh
source "$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)/common.sh"

if [[ $# -lt 1 ]]; then
  echo "Usage: $0 <path/to/libvulkan_panfrost.so>" >&2
  exit 1
fi

SO_PATH="$1"
if [[ ! -f "${SO_PATH}" ]]; then
  log_err "Binary not found: ${SO_PATH}"
  exit 1
fi

NDK_HOME="$(resolve_ndk_home)"
READELF="${NDK_HOME}/toolchains/llvm/prebuilt/linux-x86_64/bin/llvm-readelf"
if [[ ! -x "${READELF}" ]]; then
  READELF="readelf"
fi

log_info "Validating ELF binary: ${SO_PATH}"

# 1. Architecture check (AArch64)
HEADER="$("${READELF}" -h "${SO_PATH}")"
if ! grep -q "AArch64" <<< "${HEADER}"; then
  log_err "Binary is not AArch64!"
  exit 1
fi
log_info "  [OK] Architecture: ELF64 AArch64"

# 2. 16 KB page alignment check (Android 15/16 requirement)
BAD_ALIGN=0
while IFS= read -r line; do
  align_hex="$(awk '{print $NF}' <<< "${line}")"
  align_dec=$((align_hex))
  if (( align_dec < 16384 )); then
    log_err "PT_LOAD segment alignment ${align_hex} < 0x4000 (16 KB): ${line}"
    BAD_ALIGN=1
  fi
done < <("${READELF}" -lW "${SO_PATH}" | awk '$1 == "LOAD"')

if [[ "${BAD_ALIGN}" -ne 0 ]]; then
  exit 1
fi
log_info "  [OK] All PT_LOAD segments aligned >= 16 KB (0x4000)"

# 3. GNU Build ID check
BUILD_ID="$("${READELF}" -n "${SO_PATH}" | awk '/Build ID:/ {print $3; exit}')"
if [[ -z "${BUILD_ID}" ]]; then
  log_err "Missing GNU Build ID!"
  exit 1
fi
log_info "  [OK] Build ID: ${BUILD_ID}"

# 4. DT_NEEDED allowlist check (only standard Android NDK / Bionic libraries)
ALLOWED_REGEX='^(libc\.so|libm\.so|libdl\.so|liblog\.so|libnativewindow\.so|libandroid\.so|libsync\.so|libz\.so|libvndksupport\.so)$'
BAD_NEEDED=0
NEEDED_LIST=()
while IFS= read -r lib; do
  [[ -z "${lib}" ]] && continue
  NEEDED_LIST+=("${lib}")
  if [[ ! "${lib}" =~ ${ALLOWED_REGEX} ]]; then
    log_err "Unexpected DT_NEEDED library (may fail dlopen on stock Android): ${lib}"
    BAD_NEEDED=1
  fi
done < <("${READELF}" -d "${SO_PATH}" | sed -n 's/.*(NEEDED).*Shared library: \[\(.*\)\]/\1/p')

if [[ "${BAD_NEEDED}" -ne 0 ]]; then
  exit 1
fi
log_info "  [OK] DT_NEEDED: ${NEEDED_LIST[*]}"

# 5. Required Vulkan entrypoints (Android HAL exports HMI; non-Android ICD exports vk_icdGetInstanceProcAddr)
DYNSYMS="$("${READELF}" --dyn-syms -W "${SO_PATH}")"
if grep -qw "HMI" <<< "${DYNSYMS}"; then
  log_info "  [OK] Android Vulkan HAL export present (HMI)"
elif grep -qw "vk_icdGetInstanceProcAddr" <<< "${DYNSYMS}"; then
  log_info "  [OK] Vulkan ICD export present (vk_icdGetInstanceProcAddr)"
else
  log_err "Missing required Vulkan entrypoint export (neither HMI nor vk_icdGetInstanceProcAddr found)"
  exit 1
fi

# 6. Audit ALL undefined dynamic symbols against real Android NDK public sysroot libraries
API_LEVEL="${ANDROID_API_LEVEL:-35}"
SYSROOT_LIB_DIR="${NDK_HOME}/toolchains/llvm/prebuilt/linux-x86_64/sysroot/usr/lib/aarch64-linux-android/${API_LEVEL}"
if [[ -d "${SYSROOT_LIB_DIR}" ]]; then
  TMP_UND="$(mktemp)"
  TMP_PUB="$(mktemp)"
  trap 'rm -f "${TMP_UND}" "${TMP_PUB}"' EXIT

  awk '$7 == "UND" && $8 != "" { sub(/@.*/, "", $8); print $8 }' <<< "${DYNSYMS}" | sort -u > "${TMP_UND}"
  for lib in "${NEEDED_LIST[@]}"; do
    if [[ -f "${SYSROOT_LIB_DIR}/${lib}" ]]; then
      "${READELF}" --dyn-syms -W "${SYSROOT_LIB_DIR}/${lib}" \
        | awk '$7 != "UND" && $8 != "" { sub(/@.*/, "", $8); print $8 }'
    fi
  done | sort -u > "${TMP_PUB}"

  MISSING_SYMS="$(comm -23 "${TMP_UND}" "${TMP_PUB}")"
  if [[ -n "${MISSING_SYMS}" ]]; then
    log_err "Undefined symbols not exported by Android NDK API ${API_LEVEL} public libraries:"
    printf '    %s\n' ${MISSING_SYMS} >&2
    exit 1
  fi
  UND_COUNT="$(wc -l < "${TMP_UND}")"
  log_info "  [OK] All ${UND_COUNT} undefined symbols verified against Android NDK API ${API_LEVEL} sysroot"
fi

log_info "ELF validation PASSED."
