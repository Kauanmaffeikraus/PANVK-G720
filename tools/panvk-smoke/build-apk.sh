#!/usr/bin/env bash
set -euo pipefail

APP_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
# shellcheck source=../../scripts/common.sh
source "${APP_DIR}/../../scripts/common.sh"

PROFILE="poco-x8-pro-g720"
while [[ $# -gt 0 ]]; do
  case "$1" in
    --profile) PROFILE="$2"; shift 2 ;;
    *) log_err "Unknown option: $1"; exit 1 ;;
  esac
done

load_profile "${PROFILE}"
NDK_HOME="$(resolve_ndk_home)"

DRIVER_SO="${DIST_DIR}/${PROFILE}/libvulkan_panfrost.so"
if [[ ! -f "${DRIVER_SO}" ]]; then
  log_err "Built driver not found at ${DRIVER_SO}. Run ./scripts/build-android.sh --profile ${PROFILE} first."
  exit 1
fi

SDK_ROOT="${ANDROID_HOME:-${ANDROID_SDK_ROOT:-}}"
if [[ -z "${SDK_ROOT}" ]]; then
  for candidate in /opt/android-sdk /usr/local/lib/android/sdk "${HOME}/Android/Sdk"; do
    if [[ -d "${candidate}/platforms" && -d "${candidate}/build-tools" ]]; then
      SDK_ROOT="${candidate}"
      break
    fi
  done
fi

if [[ -z "${SDK_ROOT}" || ! -d "${SDK_ROOT}" ]]; then
  log_err "Android SDK not found."
  exit 1
fi

BUILD_TOOLS_DIR="$(ls -d "${SDK_ROOT}/build-tools/"* 2>/dev/null | sort -V | tail -n 1)"
PLATFORM_JAR=""
for api in 35 36 34; do
  if [[ -f "${SDK_ROOT}/platforms/android-${api}/android.jar" ]]; then
    PLATFORM_JAR="${SDK_ROOT}/platforms/android-${api}/android.jar"
    break
  fi
done

AAPT2="${BUILD_TOOLS_DIR}/aapt2"
D8="${BUILD_TOOLS_DIR}/d8"
ZIPALIGN="${BUILD_TOOLS_DIR}/zipalign"
APKSIGNER="${BUILD_TOOLS_DIR}/apksigner"

STAGE="${WORK_DIR}/panvk-smoke-apk"
OUT_DIR="${DIST_DIR}/panvk-smoke"
rm -rf "${STAGE}"
mkdir -p "${STAGE}/classes" "${STAGE}/dex" "${STAGE}/lib/arm64-v8a" "${OUT_DIR}"

# 1. Compile JNI harness (16 KB aligned)
CC="${NDK_HOME}/toolchains/llvm/prebuilt/linux-x86_64/bin/aarch64-linux-android${ANDROID_API_LEVEL}-clang"
log_info "Compiling libpanvk_smoke_jni.so (arm64-v8a, API ${ANDROID_API_LEVEL}, 16 KB aligned)..."
"${CC}" \
  -O2 -Wall -Wextra -Werror \
  -shared -fPIC \
  -Wl,-z,max-page-size=16384 \
  -Wl,--build-id=sha1 \
  -o "${STAGE}/lib/arm64-v8a/libpanvk_smoke_jni.so" \
  "${APP_DIR}/jni/panvk_smoke_jni.c" \
  "${APP_DIR}/jni/phase3_gpu_tests.c" \
  "${APP_DIR}/jni/phase4_wsi_tests.c" \
  "${APP_DIR}/jni/phase5_emu_tests.c" \
  "${APP_DIR}/jni/phase6_perf_tests.c" \
  -llog -ldl -lm -landroid -lnativewindow

# 2. Bundle libvulkan_panfrost.so right alongside the JNI library
cp -f "${DRIVER_SO}" "${STAGE}/lib/arm64-v8a/libvulkan_panfrost.so"

# 3. Package manifest & resources
"${AAPT2}" link \
  -I "${PLATFORM_JAR}" \
  --manifest "${APP_DIR}/AndroidManifest.xml" \
  -o "${STAGE}/base.apk"

# 4. Compile Java Activity -> classes.dex
javac --release 11 \
  -classpath "${PLATFORM_JAR}" \
  -d "${STAGE}/classes" \
  "${APP_DIR}/src/dev/panvkg720/smoke/MainActivity.java"

"${D8}" \
  --min-api 31 \
  --lib "${PLATFORM_JAR}" \
  --output "${STAGE}/dex" \
  "${STAGE}/classes/dev/panvkg720/smoke/"*.class

# 5. Assemble APK (extractNativeLibs=true compresses .so ~4.4x while keeping 16 KB ELF PT_LOAD on disk)
cp -f "${STAGE}/base.apk" "${STAGE}/unsigned.apk"
(cd "${STAGE}/dex" && zip -q -u "${STAGE}/unsigned.apk" classes.dex)
(cd "${STAGE}" && zip -q -u "${STAGE}/unsigned.apk" \
  lib/arm64-v8a/libpanvk_smoke_jni.so \
  lib/arm64-v8a/libvulkan_panfrost.so)

# 6. Zipalign APK
"${ZIPALIGN}" -f 4 "${STAGE}/unsigned.apk" "${STAGE}/aligned.apk"

# 7. Sign APK
KEYSTORE="${CACHE_DIR}/panvk-g720-debug.keystore"
mkdir -p "${CACHE_DIR}"
if [[ ! -f "${KEYSTORE}" ]]; then
  keytool -genkeypair -v \
    -keystore "${KEYSTORE}" \
    -storepass android \
    -keypass android \
    -alias panvkg720debug \
    -keyalg RSA -keysize 2048 -validity 10000 \
    -dname "CN=PANVK-G720 Debug, OU=Dev, O=PANVK-G720, C=BR" >/dev/null 2>&1
fi

rm -f "${OUT_DIR}"/panvk-g720-smoke-*.apk "${OUT_DIR}"/panvk-g720-smoke-*.apk.sha256
APK_PATH="${OUT_DIR}/panvk-g720-smoke-v${ADPKG_PACKAGE_VERSION}.apk"
"${APKSIGNER}" sign \
  --ks "${KEYSTORE}" \
  --ks-pass pass:android \
  --key-pass pass:android \
  --ks-key-alias panvkg720debug \
  --out "${APK_PATH}" \
  "${STAGE}/aligned.apk"

"${APKSIGNER}" verify --verbose "${APK_PATH}" | grep -E "Verified using"
sha256sum "${APK_PATH}" > "${APK_PATH}.sha256"
log_info "Built signed Phase 6.1 smoke APK: ${APK_PATH} ($(stat -c%s "${APK_PATH}") bytes)"
