#!/usr/bin/env bash
# Builds Nexa's phone app (android/) as an APK with the Qt for Android kit, and prints where it is.
#
# Needs: the Qt Android kit (aqt install-qt all_os android <version> android_arm64_v8a …), the Android
# SDK with platform-tools, a platform, build-tools and an NDK (sdkmanager), a JDK 17 or later, and the
# system's own Qt of the same version for the host tools (Debian ships androiddeployqt in
# qt6-base-dev-tools). Gradle and the Android Gradle plugin are fetched by the first build. Every path
# can be overridden through the variables below.
set -euo pipefail
cd "$(dirname "$0")/.."

# The kit must be the same version as the system's Qt, whose host tools build it (Debian's moved to 6.11.2 and the
# 6.10.2 kit stopped configuring): by default, whatever version the system's Qt is.
HOST_QT_VERSION="$( (qtpaths6 --qt-version || /usr/lib/qt6/bin/qtpaths --qt-version) 2>/dev/null || true)"
QT_VERSION="${QT_VERSION:-${HOST_QT_VERSION:-6.11.2}}"
QT_ANDROID="${QT_ANDROID:-$HOME/Qt/$QT_VERSION/android_arm64_v8a}"
QT_HOST_PATH="${QT_HOST_PATH:-/usr}"
ANDROID_SDK_ROOT="${ANDROID_SDK_ROOT:-${ANDROID_HOME:-$HOME/Android/Sdk}}"
ANDROID_NDK_ROOT="${ANDROID_NDK_ROOT:-$(ls -d "$ANDROID_SDK_ROOT"/ndk/* 2>/dev/null | sort -V | tail -n 1)}"
# OpenSSL for the APK (scripts/download-android-openssl.sh): Qt for Android has no TLS without it.
ANDROID_OPENSSL_DIR="${ANDROID_OPENSSL_DIR:-$HOME/Android/android_openssl}"
# Gradle 8.14 (Qt's) runs on Java 17 to 24: the newest JDK in that range, not the newest there is —
# and a JDK, with javac, not the JRE Debian installs by default (`apt install openjdk-21-jdk-headless`,
# or a Temurin JDK unpacked under ~/Android).
if [ -z "${JAVA_HOME:-}" ]; then
    for version in 24 23 22 21 20 19 18 17; do
        for candidate in /usr/lib/jvm/java-$version-openjdk-* "$HOME"/Android/jdk-$version*; do
            if [ -x "$candidate/bin/javac" ]; then
                JAVA_HOME="$candidate"
                break 2
            fi
        done
    done
fi
JAVA_HOME="${JAVA_HOME:-/usr/lib/jvm/a-jdk-with-javac}"
BUILD_DIR="${BUILD_DIR:-build-android}"

# Debian keeps Qt's CMake files under the multiarch directory; the kit expects to be told.
if [ -d "$QT_HOST_PATH/lib/x86_64-linux-gnu/cmake/Qt6HostInfo" ]; then
    QT_HOST_PATH_CMAKE_DIR="$QT_HOST_PATH/lib/x86_64-linux-gnu/cmake"
else
    QT_HOST_PATH_CMAKE_DIR="$QT_HOST_PATH/lib/cmake"
fi

for required in "$QT_ANDROID/lib/cmake/Qt6/qt.toolchain.cmake" "$QT_HOST_PATH_CMAKE_DIR/Qt6HostInfo" \
                "$ANDROID_SDK_ROOT/platform-tools" "${ANDROID_NDK_ROOT:-/nonexistent}/ndk-build" "$JAVA_HOME/bin/javac" \
                "$ANDROID_OPENSSL_DIR/ssl_3/arm64-v8a/libssl_3.so" "$ANDROID_OPENSSL_DIR/ssl_3/arm64-v8a/libcrypto_3.so"; do
    if [ ! -e "$required" ]; then
        echo "missing: $required" >&2
        echo "(README → \"The phone app\" lists what to install; scripts/download-android-openssl.sh fetches OpenSSL)" >&2
        exit 1
    fi
done
export JAVA_HOME ANDROID_SDK_ROOT ANDROID_NDK_ROOT

cmake -S android -B "$BUILD_DIR" -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_TOOLCHAIN_FILE="$QT_ANDROID/lib/cmake/Qt6/qt.toolchain.cmake" \
    -DQT_HOST_PATH="$QT_HOST_PATH" -DQT_HOST_PATH_CMAKE_DIR="$QT_HOST_PATH_CMAKE_DIR" \
    -DANDROID_SDK_ROOT="$ANDROID_SDK_ROOT" -DANDROID_NDK_ROOT="$ANDROID_NDK_ROOT" \
    -DNEXA_ANDROID_OPENSSL_DIR="$ANDROID_OPENSSL_DIR" \
    -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=android-28
cmake --build "$BUILD_DIR" --target nexa-phone_make_apk

# What gets signed is androiddeployqt's own output, by name. Never "the newest APK in the tree":
# this script's previous nexa-phone.apk lives there too, and on 2026-10-11 a day of "new" APKs
# were that first one signed again — the phone kept running the old app.
built="$BUILD_DIR/android-build/nexa-phone.apk"
[ -f "$built" ] || built="$(find "$BUILD_DIR/android-build/build/outputs" -name '*.apk' 2>/dev/null | head -n 1)"
[ -n "$built" ] && [ -f "$built" ] || { echo "no APK came out of the build" >&2; exit 1; }
# The library inside it must be what gradle just stripped from this build, byte for byte.
stripped="$(find "$BUILD_DIR/android-build/build/intermediates/stripped_native_libs" -name 'libnexa-phone_arm64-v8a.so' -print -quit 2>/dev/null || true)"
if [ -n "$stripped" ]; then
    packaged_sum="$(unzip -p "$built" lib/arm64-v8a/libnexa-phone_arm64-v8a.so | md5sum | cut -d' ' -f1)"
    if [ "$packaged_sum" != "$(md5sum "$stripped" | cut -d' ' -f1)" ]; then
        echo "the APK's libnexa-phone is not the one just built" >&2
        exit 1
    fi
fi
# And OpenSSL must be inside, or the app has no TLS: on 2026-10-11 an APK without it answered every
# network address with "TLS initialization failed" while localhost over adb worked. (The listing is
# read whole: `unzip | grep -q` under pipefail fails on a hit, grep leaving before unzip is done.)
contents="$(unzip -Z1 "$built")"
for lib in libcrypto_3.so libssl_3.so; do
    if ! grep -qx "lib/arm64-v8a/$lib" <<< "$contents"; then
        echo "the APK carries no $lib, so the phone app would have no TLS" >&2
        exit 1
    fi
done

# A release build comes out unsigned, and a phone installs nothing unsigned. Without a key of
# your own (KEYSTORE, KEYSTORE_ALIAS, KEYSTORE_PASS), it is signed with the usual Android debug
# key — made here if there is none — which is enough for adb install and for updates over it.
build_tools="$(ls -d "$ANDROID_SDK_ROOT"/build-tools/* | sort -V | tail -n 1)"
KEYSTORE="${KEYSTORE:-$HOME/.android/debug.keystore}"
KEYSTORE_ALIAS="${KEYSTORE_ALIAS:-androiddebugkey}"
KEYSTORE_PASS="${KEYSTORE_PASS:-android}"
if [ ! -f "$KEYSTORE" ]; then
    mkdir -p "$(dirname "$KEYSTORE")"
    "$JAVA_HOME/bin/keytool" -genkeypair -keystore "$KEYSTORE" -storepass "$KEYSTORE_PASS" \
        -alias "$KEYSTORE_ALIAS" -keypass "$KEYSTORE_PASS" -keyalg RSA -keysize 2048 -validity 10000 \
        -dname "CN=Android Debug,O=Android,C=US" >/dev/null
fi
apk="$BUILD_DIR/nexa-phone.apk"
"$build_tools/zipalign" -f -p 4 "$built" "$BUILD_DIR/nexa-phone-aligned.apk"
"$build_tools/apksigner" sign --ks "$KEYSTORE" --ks-key-alias "$KEYSTORE_ALIAS" \
    --ks-pass "pass:$KEYSTORE_PASS" --key-pass "pass:$KEYSTORE_PASS" \
    --out "$apk" "$BUILD_DIR/nexa-phone-aligned.apk"
rm -f "$BUILD_DIR/nexa-phone-aligned.apk" "$apk.idsig"
echo "APK: $apk"
echo "install with: adb install -r \"$apk\""
