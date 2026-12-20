#!/usr/bin/env bash
set -euo pipefail

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
WORK_DIR="${PANVK_WORK_DIR:-${REPO_ROOT}/.work}"
CACHE_DIR="${PANVK_CACHE_DIR:-${HOME}/.cache/panvk-g720}"
DIST_DIR="${PANVK_DIST_DIR:-${REPO_ROOT}/dist}"

# shellcheck source=../sources.lock
source "${REPO_ROOT}/sources.lock"

load_profile() {
  local profile="${1:-poco-x8-pro-g720}"
  local profile_file="${REPO_ROOT}/profiles/${profile}.env"
  if [[ ! -f "${profile_file}" ]]; then
    echo "ERROR: Profile not found: ${profile_file}" >&2
    exit 1
  fi
  # shellcheck disable=SC1090
  source "${profile_file}"
}

resolve_ndk_home() {
  if [[ -n "${ANDROID_NDK_HOME:-}" && -d "${ANDROID_NDK_HOME}/toolchains/llvm/prebuilt/linux-x86_64/bin" ]]; then
    echo "${ANDROID_NDK_HOME}"
    return 0
  fi
  local default_ndk="${CACHE_DIR}/android-ndk-${ANDROID_NDK_VERSION}"
  if [[ -d "${default_ndk}/toolchains/llvm/prebuilt/linux-x86_64/bin" ]]; then
    echo "${default_ndk}"
    return 0
  fi
  echo "ERROR: Android NDK ${ANDROID_NDK_VERSION} not found. Run ./scripts/setup-env.sh or set ANDROID_NDK_HOME." >&2
  exit 1
}

log_info() {
  echo "[panvk-g720] $*"
}

log_err() {
  echo "[panvk-g720] ERROR: $*" >&2
}
