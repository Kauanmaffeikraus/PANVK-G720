#!/usr/bin/env bash
set -euo pipefail

# shellcheck source=common.sh
source "$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)/common.sh"

PROFILE="poco-x8-pro-g720"
CHECK_ONLY=0

while [[ $# -gt 0 ]]; do
  case "$1" in
    --profile) PROFILE="$2"; shift 2 ;;
    --check) CHECK_ONLY=1; shift ;;
    *) log_err "Unknown option: $1"; exit 1 ;;
  esac
done

load_profile "${PROFILE}"
MESA_DIR="${WORK_DIR}/mesa"

if [[ ! -e "${MESA_DIR}/.git" ]]; then
  log_err "Mesa checkout not found at ${MESA_DIR}. Run ./scripts/fetch-mesa.sh first."
  exit 1
fi

APPLIED=0
PATCH_HASH_INPUT=""

TMP_INDEX=""
if [[ "${CHECK_ONLY}" -eq 1 ]]; then
  TMP_INDEX="$(mktemp "${TMPDIR:-/tmp}/panvk-patch-check.XXXXXX")"
  rm -f "${TMP_INDEX}"
  trap 'rm -f "${TMP_INDEX}"' EXIT
  GIT_INDEX_FILE="${TMP_INDEX}" git -C "${MESA_DIR}" read-tree HEAD
fi

for family in ${PATCH_FAMILIES}; do
  family_dir="${REPO_ROOT}/patches/${family}"
  if [[ ! -d "${family_dir}" ]]; then
    continue
  fi
  shopt -s nullglob
  patch_files=("${family_dir}"/*.patch)
  shopt -u nullglob

  for p in "${patch_files[@]}"; do
    rel="${p#${REPO_ROOT}/}"
    log_info "Checking patch: ${rel}"
    if [[ "${CHECK_ONLY}" -eq 1 ]]; then
      GIT_INDEX_FILE="${TMP_INDEX}" git -C "${MESA_DIR}" apply --cached --whitespace=nowarn "${p}"
    else
      git -C "${MESA_DIR}" apply --check --whitespace=nowarn "${p}"
      git -C "${MESA_DIR}" apply --whitespace=nowarn "${p}"
    fi
    PATCH_HASH_INPUT+="$(sha256sum "${p}" | awk '{print $1}') ${rel}"$'\n'
    APPLIED=$((APPLIED + 1))
  done
done

SERIES_SHA="$(printf '%s' "${PATCH_HASH_INPUT}" | sha256sum | awk '{print $1}')"
mkdir -p "${WORK_DIR}"
cat > "${WORK_DIR}/patch-series.meta" <<EOF
PROFILE=${PROFILE}
MESA_REF=${MESA_REF}
MESA_COMMIT=${MESA_COMMIT}
PATCH_COUNT=${APPLIED}
PATCH_SERIES_SHA256=${SERIES_SHA}
EOF

if [[ "${CHECK_ONLY}" -eq 1 ]]; then
  log_info "Patch check passed (${APPLIED} patches, series sha256=${SERIES_SHA:0:12})."
else
  log_info "Applied ${APPLIED} patches cleanly (series sha256=${SERIES_SHA:0:12})."
fi
