#!/usr/bin/env bash
set -euo pipefail

# shellcheck source=common.sh
source "$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)/common.sh"

PROFILE="poco-x8-pro-g720"
VERSION_OVERRIDE=""

while [[ $# -gt 0 ]]; do
  case "$1" in
    --profile) PROFILE="$2"; shift 2 ;;
    --version) VERSION_OVERRIDE="$2"; shift 2 ;;
    *) log_err "Unknown option: $1"; exit 1 ;;
  esac
done

load_profile "${PROFILE}"
OUT_DIR="${DIST_DIR}/${PROFILE}"
SO_PATH="${OUT_DIR}/libvulkan_panfrost.so"

if [[ ! -f "${SO_PATH}" ]]; then
  log_err "Built binary not found: ${SO_PATH}. Run ./scripts/build-android.sh --profile ${PROFILE} first."
  exit 1
fi

"${REPO_ROOT}/scripts/validate-elf.sh" "${SO_PATH}"

PKG_VERSION="${VERSION_OVERRIDE:-${ADPKG_PACKAGE_VERSION}}"
GIT_SHORT="$(git -C "${REPO_ROOT}" rev-parse --short HEAD 2>/dev/null || echo "uncommitted")"
MESA_SHORT="${MESA_COMMIT:0:10}"
PATCH_COUNT="0"
PATCH_SERIES_SHA256="none"
if [[ -f "${WORK_DIR}/patch-series.meta" ]]; then
  # shellcheck disable=SC1091
  source "${WORK_DIR}/patch-series.meta"
fi

STAGE_DIR="${WORK_DIR}/adpkg-${PROFILE}"
rm -rf "${STAGE_DIR}"
mkdir -p "${STAGE_DIR}"

cp -f "${SO_PATH}" "${STAGE_DIR}/${ADPKG_LIBRARY_NAME}"

cat > "${STAGE_DIR}/meta.json" <<EOF
{
  "schemaVersion": 1,
  "name": "${ADPKG_NAME}",
  "description": "Mesa PanVK (${MESA_REF}, git-${MESA_SHORT}, ${PATCH_COUNT} patches, DMA-BUF Export + Placed Maps + L2-Warm Async CSF + Android Shader Cache + GPU BC1-BC7) for ${TARGET_DEVICE} / ${TARGET_GPU}",
  "author": "${ADPKG_AUTHOR}",
  "packageVersion": "${PKG_VERSION}",
  "vendor": "${ADPKG_VENDOR}",
  "driverVersion": "${MESA_REF}-${MESA_SHORT}+p${PATCH_COUNT}",
  "minApi": ${ANDROID_MIN_API},
  "libraryName": "${ADPKG_LIBRARY_NAME}"
}
EOF

rm -f "${OUT_DIR}/PanVK-G720-${PROFILE}-"*.zip "${OUT_DIR}/PanVK-G720-${PROFILE}-"*.zip.sha256
ZIP_NAME="PanVK-G720-${PROFILE}-${PKG_VERSION}.zip"
ZIP_PATH="${OUT_DIR}/${ZIP_NAME}"
rm -f "${ZIP_PATH}"

(
  cd "${STAGE_DIR}"
  zip -q -9 "${ZIP_PATH}" meta.json "${ADPKG_LIBRARY_NAME}"
)

SO_SHA256="$(sha256sum "${SO_PATH}" | awk '{print $1}')"
ZIP_SHA256="$(sha256sum "${ZIP_PATH}" | awk '{print $1}')"

cat > "${OUT_DIR}/PROVENANCE.txt" <<EOF
PANVK-G720 Build Provenance
===========================
Profile:            ${PROFILE}
Target Device:      ${TARGET_DEVICE}
Target SoC:         ${TARGET_SOC}
Target GPU:         ${TARGET_GPU}
Android API:        ${ANDROID_API_LEVEL} (minApi ${ANDROID_MIN_API})
Repo Commit:        ${GIT_SHORT}
Mesa Ref:           ${MESA_REF}
Mesa Commit:        ${MESA_COMMIT}
Android NDK:        ${ANDROID_NDK_VERSION}
Patch Count:        ${PATCH_COUNT}
Patch Series SHA:   ${PATCH_SERIES_SHA256}
Binary SHA-256:     ${SO_SHA256}  ${ADPKG_LIBRARY_NAME}
Package SHA-256:    ${ZIP_SHA256}  ${ZIP_NAME}
EOF

sha256sum "${ZIP_PATH}" > "${ZIP_PATH}.sha256"
log_info "Packaged Adrenotools ZIP: ${ZIP_PATH}"
cat "${OUT_DIR}/PROVENANCE.txt"
