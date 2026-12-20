#!/usr/bin/env bash
set -euo pipefail

# shellcheck source=common.sh
source "$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)/common.sh"

MESA_DIR="${WORK_DIR}/mesa"
HOST_BUILD_DIR="${WORK_DIR}/build-host-tools"
HOST_PREFIX="${WORK_DIR}/host-tools"

if [[ ! -d "${MESA_DIR}" ]]; then
  log_err "Mesa source not found at ${MESA_DIR}. Run ./scripts/fetch-mesa.sh first."
  exit 1
fi

# Ensure LLVM 18 tools (llvm-config, clang) are discoverable on Ubuntu 24.04
if [[ -d "/usr/lib/llvm-18/bin" ]]; then
  export PATH="/usr/lib/llvm-18/bin:${PATH}"
fi

if [[ -x "${HOST_PREFIX}/bin/mesa_clc" && -x "${HOST_PREFIX}/bin/panfrost_compile" ]]; then
  log_info "Host offline compilers already built at ${HOST_PREFIX}/bin"
  exit 0
fi

log_info "Configuring host offline compilers (mesa_clc + panfrost precomp-compiler)..."
rm -rf "${HOST_BUILD_DIR}" "${HOST_PREFIX}"

meson setup "${HOST_BUILD_DIR}" "${MESA_DIR}" \
  -Dprefix="${HOST_PREFIX}" \
  -Dbuildtype=release \
  -Dstrip=true \
  -Dplatforms= \
  -Dgallium-drivers= \
  -Dvulkan-drivers= \
  -Dglx=disabled \
  -Degl=disabled \
  -Dopengl=false \
  -Dgles1=disabled \
  -Dgles2=disabled \
  -Dshared-glapi=disabled \
  -Dmesa-clc=enabled \
  -Dinstall-mesa-clc=true \
  -Dtools=panfrost \
  -Dinstall-precomp-compiler=true \
  -Dpanfrost-rust=false

log_info "Compiling and installing host offline compilers..."
ninja -C "${HOST_BUILD_DIR}"
meson install -C "${HOST_BUILD_DIR}"

log_info "Installed host compilers:"
ls -la "${HOST_PREFIX}/bin"
