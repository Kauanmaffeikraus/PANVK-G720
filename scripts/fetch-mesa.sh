#!/usr/bin/env bash
set -euo pipefail

# shellcheck source=common.sh
source "$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)/common.sh"

MESA_DIR="${WORK_DIR}/mesa"
mkdir -p "${WORK_DIR}"

if [[ ! -d "${MESA_DIR}/.git" ]]; then
  log_info "Initializing Mesa checkout in ${MESA_DIR}..."
  mkdir -p "${MESA_DIR}"
  git -C "${MESA_DIR}" init -q
  git -C "${MESA_DIR}" remote add origin "${MESA_REPO}"
fi

CURRENT_HEAD="$(git -C "${MESA_DIR}" rev-parse HEAD 2>/dev/null || true)"
if [[ "${CURRENT_HEAD}" != "${MESA_COMMIT}" ]]; then
  log_info "Fetching pinned Mesa commit ${MESA_COMMIT} (${MESA_REF})..."
  git -C "${MESA_DIR}" fetch --depth 1 origin "${MESA_COMMIT}"
  git -C "${MESA_DIR}" checkout -f -q "${MESA_COMMIT}"
else
  log_info "Resetting existing Mesa checkout to clean pinned commit ${MESA_COMMIT}..."
  git -C "${MESA_DIR}" reset --hard -q "${MESA_COMMIT}"
fi

git -C "${MESA_DIR}" clean -fd -q
log_info "Mesa ready at $(git -C "${MESA_DIR}" log -1 --oneline)"
