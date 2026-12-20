#!/usr/bin/env bash
set -euo pipefail

# shellcheck source=common.sh
source "$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)/common.sh"

PROFILE="poco-x8-pro-g720"
CLEAN=0

while [[ $# -gt 0 ]]; do
  case "$1" in
    --profile) PROFILE="$2"; shift 2 ;;
    --clean) CLEAN=1; shift ;;
    *) log_err "Unknown option: $1"; exit 1 ;;
  esac
done

load_profile "${PROFILE}"
NDK_HOME="$(resolve_ndk_home)"
MESA_DIR="${WORK_DIR}/mesa"
HOST_PREFIX="${WORK_DIR}/host-tools"
BUILD_DIR="${WORK_DIR}/build-android-${PROFILE}"
CROSS_FILE="${WORK_DIR}/android-aarch64-${PROFILE}.ini"
OUT_DIR="${DIST_DIR}/${PROFILE}"

if [[ ! -d "${MESA_DIR}" ]]; then
  log_err "Mesa source not found at ${MESA_DIR}. Run ./scripts/fetch-mesa.sh first."
  exit 1
fi

if [[ ! -x "${HOST_PREFIX}/bin/mesa_clc" ]]; then
  log_err "Host offline compilers not found in ${HOST_PREFIX}/bin. Run ./scripts/build-host-tools.sh first."
  exit 1
fi

export PATH="${HOST_PREFIX}/bin:${PATH}"

sed \
  -e "s|@NDK_PATH@|${NDK_HOME}|g" \
  -e "s|@API_LEVEL@|${ANDROID_API_LEVEL}|g" \
  "${REPO_ROOT}/meson/android-aarch64.ini.in" > "${CROSS_FILE}"

if [[ "${CLEAN}" -eq 1 ]]; then
  rm -rf "${BUILD_DIR}"
fi

MESON_ARGS=(
  --cross-file "${CROSS_FILE}"
  -Dbuildtype="${BUILD_TYPE}"
  -Dplatforms=android
  -Dplatform-sdk-version="${ANDROID_API_LEVEL}"
  -Dandroid-stub=true
  -Dandroid-libbacktrace=disabled
  -Degl=disabled
  -Dglx=disabled
  -Dopengl=false
  -Dgles1=disabled
  -Dgles2=disabled
  -Dgallium-drivers=
  -Dvulkan-drivers=panfrost
  -Dpanfrost-rust=false
  -Dllvm=disabled
  -Dvalgrind=disabled
  -Dzstd=disabled
  -Dlibunwind=disabled
  -Dbuild-tests=false
  -Dallow-fallback-for=libdrm
  -Dlibdrm:default_library=static
  -Dmesa-clc=system
  -Dprecomp-compiler=system
)

# Pass -Dpanfrost-kmds once patches/01-build-android introduces it in meson.options
if grep -q "'panfrost-kmds'" "${MESA_DIR}/meson.options" 2>/dev/null; then
  MESON_ARGS+=("-Dpanfrost-kmds=${PANFROST_KMDS}")
fi

if [[ ! -d "${BUILD_DIR}" ]]; then
  log_info "Configuring Android PanVK build (${PROFILE}, API ${ANDROID_API_LEVEL})..."
  meson setup "${BUILD_DIR}" "${MESA_DIR}" "${MESON_ARGS[@]}"
else
  log_info "Reconfiguring existing Android PanVK build (${PROFILE})..."
  meson configure "${BUILD_DIR}" "${MESON_ARGS[@]:2}"
fi

log_info "Compiling libvulkan_panfrost.so..."
ninja -C "${BUILD_DIR}" src/panfrost/vulkan/libvulkan_panfrost.so

mkdir -p "${OUT_DIR}"
RAW_SO="${BUILD_DIR}/src/panfrost/vulkan/libvulkan_panfrost.so"
cp -f "${RAW_SO}" "${OUT_DIR}/libvulkan_panfrost.debug.so"
cp -f "${RAW_SO}" "${OUT_DIR}/libvulkan_panfrost.so"
"${NDK_HOME}/toolchains/llvm/prebuilt/linux-x86_64/bin/llvm-strip" --strip-unneeded "${OUT_DIR}/libvulkan_panfrost.so"

log_info "Build complete:"
ls -lh "${OUT_DIR}/libvulkan_panfrost.so" "${OUT_DIR}/libvulkan_panfrost.debug.so"
