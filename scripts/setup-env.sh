#!/usr/bin/env bash
set -euo pipefail

# shellcheck source=common.sh
source "$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)/common.sh"

SKIP_APT=0
while [[ $# -gt 0 ]]; do
  case "$1" in
    --skip-apt) SKIP_APT=1; shift ;;
    *) log_err "Unknown option: $1"; exit 1 ;;
  esac
done

if [[ "${SKIP_APT}" -eq 0 ]]; then
  log_info "Installing Ubuntu/Debian host build dependencies..."
  sudo DEBIAN_FRONTEND=noninteractive apt-get update -qq
  sudo DEBIAN_FRONTEND=noninteractive apt-get install -y -qq \
    bison flex glslang-tools spirv-tools \
    libclc-18-dev llvm-18-dev libclang-18-dev libclang-cpp18-dev libllvmspirvlib-18-dev \
    zlib1g-dev libexpat1-dev libelf-dev libzstd-dev libdrm-dev \
    pkg-config ninja-build cmake unzip zip patchelf binutils curl git
fi

log_info "Ensuring Python build dependencies (meson, mako, pyyaml, packaging)..."
python3 -m pip install -q "meson>=1.4" mako pyyaml packaging

mkdir -p "${CACHE_DIR}"
NDK_DIR="${CACHE_DIR}/android-ndk-${ANDROID_NDK_VERSION}"
NDK_ZIP="${CACHE_DIR}/android-ndk-${ANDROID_NDK_VERSION}-linux.zip"

if [[ -d "${NDK_DIR}/toolchains/llvm/prebuilt/linux-x86_64/bin" ]]; then
  log_info "Android NDK ${ANDROID_NDK_VERSION} already installed at ${NDK_DIR}"
else
  if [[ ! -f "${NDK_ZIP}" ]]; then
    log_info "Downloading Android NDK ${ANDROID_NDK_VERSION}..."
    curl -fSL -o "${NDK_ZIP}" "${ANDROID_NDK_URL}"
  fi
  log_info "Verifying Android NDK SHA-256..."
  echo "${ANDROID_NDK_SHA256}  ${NDK_ZIP}" | sha256sum -c -
  log_info "Extracting Android NDK ${ANDROID_NDK_VERSION}..."
  unzip -q "${NDK_ZIP}" -d "${CACHE_DIR}"
fi

log_info "Environment ready. ANDROID_NDK_HOME=${NDK_DIR}"
