#!/usr/bin/env bash
set -euo pipefail

APP_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PROBE_DIR="$(cd "${APP_DIR}/.." && pwd)"
# shellcheck source=../../../scripts/common.sh
source "${PROBE_DIR}/../../scripts/common.sh"

load_profile "poco-x8-pro-g720"
NDK_HOME="$(resolve_ndk_home)"

# Locate Android SDK (local VM or GitHub Actions runner)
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
  log_err "Android SDK not found. Set ANDROID_HOME or install Android build-tools/platforms."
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

if [[ -z "${BUILD_TOOLS_DIR}" || -z "${PLATFORM_JAR}" ]]; then
  log_err "Android build-tools or android.jar not found under ${SDK_ROOT}"
  exit 1
fi

AAPT2="${BUILD_TOOLS_DIR}/aapt2"
D8="${BUILD_TOOLS_DIR}/d8"
ZIPALIGN="${BUILD_TOOLS_DIR}/zipalign"
APKSIGNER="${BUILD_TOOLS_DIR}/apksigner"

STAGE="${WORK_DIR}/kbase-probe-apk"
OUT_DIR="${DIST_DIR}/kbase-probe"
rm -rf "${STAGE}"
mkdir -p "${STAGE}/classes" "${STAGE}/dex" "${STAGE}/lib/arm64-v8a" "${OUT_DIR}"

# 1. Compile JNI shared library (16 KB aligned, arm64-v8a)
CC="${NDK_HOME}/toolchains/llvm/prebuilt/linux-x86_64/bin/aarch64-linux-android${ANDROID_API_LEVEL}-clang"
log_info "Compiling libkbase_probe_jni.so (arm64-v8a, API ${ANDROID_API_LEVEL}, 16 KB aligned)..."
"${CC}" \
  -O2 -Wall -Wextra -Werror \
  -shared -fPIC \
  -Wl,-z,max-page-size=16384 \
  -Wl,--build-id=sha1 \
  -o "${STAGE}/lib/arm64-v8a/libkbase_probe_jni.so" \
  "${APP_DIR}/jni/kbase_probe_jni.c" \
  -llog -ldl

# 2. Package manifest & resources with aapt2
log_info "Linking APK manifest with aapt2..."
"${AAPT2}" link \
  -I "${PLATFORM_JAR}" \
  --manifest "${APP_DIR}/AndroidManifest.xml" \
  -o "${STAGE}/base.apk"

# 3. Compile Java Activity and convert to classes.dex with d8
log_info "Compiling MainActivity.java and generating classes.dex..."
javac --release 11 \
  -classpath "${PLATFORM_JAR}" \
  -d "${STAGE}/classes" \
  "${APP_DIR}/src/dev/panvkg720/probe/MainActivity.java"

"${D8}" \
  --min-api 31 \
  --lib "${PLATFORM_JAR}" \
  --output "${STAGE}/dex" \
  "${STAGE}/classes/dev/panvkg720/probe/"*.class

# 4. Add classes.dex and uncompressed 16 KB-aligned native .so to APK
cp -f "${STAGE}/base.apk" "${STAGE}/unsigned.apk"
(
  cd "${STAGE}/dex"
  zip -q -u "${STAGE}/unsigned.apk" classes.dex
)
(
  cd "${STAGE}"
  # Store native .so uncompressed (-0) for extractNativeLibs=false + 16 KB alignment
  zip -q -0 -u "${STAGE}/unsigned.apk" lib/arm64-v8a/libkbase_probe_jni.so
)

# 5. Zipalign with 16 KB page alignment for shared libraries (-P 16)
log_info "Aligning APK with 16 KB page alignment..."
if "${ZIPALIGN}" -P 16 -f 4 "${STAGE}/unsigned.apk" "${STAGE}/aligned.apk" 2>/dev/null; then
  log_info "  [OK] zipalign -P 16 succeeded"
else
  "${ZIPALIGN}" -p -f 4 "${STAGE}/unsigned.apk" "${STAGE}/aligned.apk"
  log_info "  [OK] zipalign -p -f 4 succeeded"
fi

# 6. Sign APK with deterministic debug keystore (cached locally)
KEYSTORE="${CACHE_DIR}/panvk-g720-debug.keystore"
mkdir -p "${CACHE_DIR}"
if [[ ! -f "${KEYSTORE}" ]]; then
  log_info "Generating debug signing keystore at ${KEYSTORE}..."
  keytool -genkeypair -v \
    -keystore "${KEYSTORE}" \
    -storepass android \
    -keypass android \
    -alias panvkg720debug \
    -keyalg RSA -keysize 2048 -validity 10000 \
    -dname "CN=PANVK-G720 Debug, OU=Dev, O=PANVK-G720, C=BR" >/dev/null 2>&1
fi

APK_PATH="${OUT_DIR}/panvk-g720-probe-v0.1.0.apk"
log_info "Signing APK with apksigner (v2/v3)..."
"${APKSIGNER}" sign \
  --ks "${KEYSTORE}" \
  --ks-pass pass:android \
  --key-pass pass:android \
  --ks-key-alias panvkg720debug \
  --out "${APK_PATH}" \
  "${STAGE}/aligned.apk"

"${APKSIGNER}" verify --verbose "${APK_PATH}" | grep -E "Verified using"
sha256sum "${APK_PATH}" > "${APK_PATH}.sha256"
log_info "Built signed test APK: ${APK_PATH} ($(stat -c%s "${APK_PATH}") bytes)"
