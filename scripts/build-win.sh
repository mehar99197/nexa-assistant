#!/usr/bin/env bash
# Cross-builds the Windows x64 release of Nexa Assistant on a Linux host using Docker
# (MinGW-w64 GCC + Qt 6.8.3 win64_mingw + OpenSSL 3 + libqrencode + whisper.cpp + NSIS),
# runs static PE / recursive DLL-closure checks and a Wine smoke test, optionally signs with
# osslsigncode, and writes:
#   dist/nexa-assistant-<version>-win64-setup.exe
#   dist/nexa-assistant-<version>-win64-portable.zip
#
#   scripts/build-win.sh [--build-dir build-win] [--out dist] [--skip-configure] [--with-tests]
#
# Requires on host: docker (and network on first run to populate ~/.cache/nexa/win64-sdk).
# Optional env vars:
#   NEXA_WIN_CACHE        override cache root (default ~/.cache/nexa)
#   QT_HOST_DIR           host Linux Qt 6.8.3 directory (default ~/Qt/6.8.3/gcc_64)
#   QT_MIRROR             aqt/Qt mirror URL (default https://mirror.maeen.sa/qtproject)
#   WINDOWS_CERT_P12      optional base64-encoded PKCS#12 or path to .p12/.pfx for Authenticode
#   WINDOWS_CERT_PASSWORD password for WINDOWS_CERT_P12
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_REL="build-win"
OUT="$ROOT/dist"
CONFIGURE=1
WITH_TESTS=0

while [[ $# -gt 0 ]]; do
    case "$1" in
        --build-dir) BUILD_REL="$2"; shift 2 ;;
        --out) OUT="$2"; shift 2 ;;
        --skip-configure) CONFIGURE=0; shift ;;
        --with-tests) WITH_TESTS=1; shift ;;
        -h|--help)
            sed -n '2,18p' "${BASH_SOURCE[0]}"
            exit 0
            ;;
        *) echo "unknown option $1" >&2; exit 2 ;;
    esac
done

mkdir -p "$OUT"
OUT="$(cd "$OUT" && pwd)"

# Linux shipped as 1.0.2 and is frozen: a Windows build must not carry a change Linux would compile.
python3 -I "$ROOT/scripts/linux_freeze.py" check || {
    echo "Refusing to build: the change above reaches Linux (see scripts/linux_freeze.py)." >&2
    exit 1
}

command -v docker >/dev/null 2>&1 || { echo "docker is required" >&2; exit 1; }

VERSION="$(sed -n 's/^\s*VERSION \([0-9][0-9.]*\).*/\1/p' "$ROOT/CMakeLists.txt" | head -1)"
[[ -n "$VERSION" ]] || { echo "could not read project version from CMakeLists.txt" >&2; exit 1; }
echo "== Nexa Assistant $VERSION (Windows x64 cross-build)"

CACHE_ROOT="${NEXA_WIN_CACHE:-${XDG_CACHE_HOME:-$HOME/.cache}/nexa}"
DL_CACHE="$CACHE_ROOT/downloads"
SDK_CACHE="$CACHE_ROOT/win64-sdk"
WORK_CACHE="$CACHE_ROOT/win64-work"
BUILDER_IMAGE="${NEXA_WIN_IMAGE:-nexa-win-builder:24.04}"
QT_VERSION="${QT_VERSION:-6.8.3}"
QT_MIRROR="${QT_MIRROR:-https://mirror.maeen.sa/qtproject}"
QT_HOST_DIR="${QT_HOST_DIR:-$HOME/Qt/${QT_VERSION}/gcc_64}"

mkdir -p "$DL_CACHE" "$SDK_CACHE" "$WORK_CACHE/$BUILD_REL" "$WORK_CACHE/wineprefix"

# ── 1. Ensure Docker builder image exists ────────────────────────────────────────────────────────────────────
DOCKERFILE_HASH="$(sha256sum <(cat <<'EOF'
FROM ubuntu:24.04
ENV DEBIAN_FRONTEND=noninteractive
RUN apt-get update -qq && apt-get install -y --no-install-recommends \
    ca-certificates curl bzip2 xz-utils zstd unzip zip p7zip-full file make \
    cmake ninja-build pkg-config python3 python3-pip python3-venv \
    g++-mingw-w64-x86-64-posix gcc-mingw-w64-x86-64-posix binutils-mingw-w64-x86-64 \
    nsis osslsigncode wine64 \
    libgl1 libegl1 libxkbcommon0 libfontconfig1 libfreetype6 libdbus-1-3 \
    && rm -rf /var/lib/apt/lists/*
RUN python3 -m venv /opt/aqt-venv \
    && /opt/aqt-venv/bin/pip install --no-cache-dir aqtinstall==3.3.0 \
    && ln -s /opt/aqt-venv/bin/aqt /usr/local/bin/aqt
RUN apt-get update -qq && apt-get install -y --no-install-recommends perl && rm -rf /var/lib/apt/lists/*
RUN python3 -c 'p="/usr/x86_64-w64-mingw32/include/processthreadsapi.h"; s=open(p).read(); needle="  WINBASEAPI WINBOOL WINAPI SetProcessInformation (HANDLE hProcess, PROCESS_INFORMATION_CLASS ProcessInformationClass, LPVOID ProcessInformation, DWORD ProcessInformationSize);\n#endif"; add="\n#ifndef THREAD_POWER_THROTTLING_CURRENT_VERSION\n#define THREAD_POWER_THROTTLING_CURRENT_VERSION 1\n#define THREAD_POWER_THROTTLING_EXECUTION_SPEED 0x1\n#define THREAD_POWER_THROTTLING_VALID_FLAGS (THREAD_POWER_THROTTLING_EXECUTION_SPEED)\n  typedef struct _THREAD_POWER_THROTTLING_STATE {\n    ULONG Version;\n    ULONG ControlMask;\n    ULONG StateMask;\n  } THREAD_POWER_THROTTLING_STATE, *PTHREAD_POWER_THROTTLING_STATE;\n#endif"; assert needle in s; open(p,"w").write(s.replace(needle, needle+add, 1)) if "THREAD_POWER_THROTTLING_STATE" not in s else None'
EOF
) | awk '{print $1}')"

CURRENT_HASH="$(docker image inspect "$BUILDER_IMAGE" --format '{{index .Config.Labels "nexa.dockerfile.hash"}}' 2>/dev/null || true)"
if [[ "$CURRENT_HASH" != "$DOCKERFILE_HASH" ]]; then
    echo "== Building Docker image $BUILDER_IMAGE..."
    TMP_CTX="$(mktemp -d)"
    trap 'rm -rf "$TMP_CTX"' EXIT
    cat >"$TMP_CTX/Dockerfile" <<EOF
FROM ubuntu:24.04
LABEL nexa.dockerfile.hash="$DOCKERFILE_HASH"
ENV DEBIAN_FRONTEND=noninteractive
RUN apt-get update -qq && apt-get install -y --no-install-recommends \\
    ca-certificates curl bzip2 xz-utils zstd unzip zip p7zip-full file make \\
    cmake ninja-build pkg-config python3 python3-pip python3-venv \\
    g++-mingw-w64-x86-64-posix gcc-mingw-w64-x86-64-posix binutils-mingw-w64-x86-64 \\
    nsis osslsigncode wine64 \\
    libgl1 libegl1 libxkbcommon0 libfontconfig1 libfreetype6 libdbus-1-3 \\
    && rm -rf /var/lib/apt/lists/*
RUN python3 -m venv /opt/aqt-venv \\
    && /opt/aqt-venv/bin/pip install --no-cache-dir aqtinstall==3.3.0 \\
    && ln -s /opt/aqt-venv/bin/aqt /usr/local/bin/aqt
RUN apt-get update -qq && apt-get install -y --no-install-recommends perl && rm -rf /var/lib/apt/lists/*
RUN python3 -c 'p="/usr/x86_64-w64-mingw32/include/processthreadsapi.h"; s=open(p).read(); needle="  WINBASEAPI WINBOOL WINAPI SetProcessInformation (HANDLE hProcess, PROCESS_INFORMATION_CLASS ProcessInformationClass, LPVOID ProcessInformation, DWORD ProcessInformationSize);\\n#endif"; add="\\n#ifndef THREAD_POWER_THROTTLING_CURRENT_VERSION\\n#define THREAD_POWER_THROTTLING_CURRENT_VERSION 1\\n#define THREAD_POWER_THROTTLING_EXECUTION_SPEED 0x1\\n#define THREAD_POWER_THROTTLING_VALID_FLAGS (THREAD_POWER_THROTTLING_EXECUTION_SPEED)\\n  typedef struct _THREAD_POWER_THROTTLING_STATE {\\n    ULONG Version;\\n    ULONG ControlMask;\\n    ULONG StateMask;\\n  } THREAD_POWER_THROTTLING_STATE, *PTHREAD_POWER_THROTTLING_STATE;\\n#endif"; assert needle in s; open(p,"w").write(s.replace(needle, needle+add, 1)) if "THREAD_POWER_THROTTLING_STATE" not in s else None'
EOF
    docker build -t "$BUILDER_IMAGE" "$TMP_CTX"
    rm -rf "$TMP_CTX"
    trap - EXIT
fi

# ── 2. Prepare host mounts (space-free paths inside container) ───────────────────────────────────────────────
DOCKER_ARGS=(
    --rm
    -u "$(id -u):$(id -g)"
    -e "HOME=/work/home"
    -e "WINEPREFIX=/work/wineprefix"
    -e "WINEDEBUG=-all"
    -e "QT_VERSION=$QT_VERSION"
    -e "QT_MIRROR=$QT_MIRROR"
    -e "NEXA_VERSION=$VERSION"
    -e "BUILD_REL=$BUILD_REL"
    -e "CONFIGURE=$CONFIGURE"
    -e "WITH_TESTS=$WITH_TESTS"
    -e "WINDOWS_CERT_P12=${WINDOWS_CERT_P12:-}"
    -e "WINDOWS_CERT_PASSWORD=${WINDOWS_CERT_PASSWORD:-}"
    -v "$ROOT:/src:ro"
    -v "$OUT:/out"
    -v "$DL_CACHE:/cache/downloads"
    -v "$SDK_CACHE:/cache/sdk"
    -v "$WORK_CACHE:/work"
    -w /work
)

if [[ -x "$QT_HOST_DIR/libexec/moc" ]]; then
    DOCKER_ARGS+=(-v "$QT_HOST_DIR:/opt/qt6-host:ro" -e "HAVE_HOST_QT=1")
else
    DOCKER_ARGS+=(-e "HAVE_HOST_QT=0")
fi

mkdir -p "$WORK_CACHE/home"

# ── 3. Run SDK prep, cross-compile, staging, Wine smoke, signing & packaging inside container ────────────────
docker run -i "${DOCKER_ARGS[@]}" "$BUILDER_IMAGE" bash -s <<'CONTAINER_EOF'
set -euo pipefail

QT_WIN_DIR="/cache/sdk/Qt/${QT_VERSION}/mingw_64"
SDK_PREFIX="/cache/sdk/prefix"
HOST_QT_DIR="/opt/qt6-host"
if [[ "$HAVE_HOST_QT" != "1" ]]; then
    HOST_QT_DIR="/cache/sdk/Qt/${QT_VERSION}/gcc_64"
fi

mkdir -p /cache/downloads /cache/sdk /work/home "$SDK_PREFIX/bin" "$SDK_PREFIX/lib/pkgconfig" "$SDK_PREFIX/include"

fetch() { # url target [sha256]
    local url="$1" target="$2" expected="${3:-}"
    if [[ ! -f "$target" ]]; then
        echo "== Fetching $(basename "$target")..."
        curl -fL --retry 3 -sS -o "$target.part" "$url"
        mv "$target.part" "$target"
    fi
    if [[ -n "$expected" ]]; then
        echo "$expected  $target" | sha256sum --check --quiet - || {
            rm -f "$target"
            echo "checksum mismatch for $target" >&2
            exit 1
        }
    fi
}

# 3a. Host Qt tools (if not mounted from host)
if [[ ! -x "$HOST_QT_DIR/libexec/moc" ]]; then
    echo "== Installing Linux host Qt ${QT_VERSION} tools for cross-compiling..."
    aqt install-qt -O /cache/sdk/Qt -b "$QT_MIRROR" linux desktop "$QT_VERSION" linux_gcc_64 \
        -m qthttpserver qtwebsockets qtmultimedia qtspeech
fi

# 3b. Windows Qt 6.8.3 MinGW64
if [[ ! -f "$QT_WIN_DIR/bin/Qt6Core.dll" || ! -f "$QT_WIN_DIR/bin/Qt6HttpServer.dll" || ! -f "$QT_WIN_DIR/bin/Qt6TextToSpeech.dll" ]]; then
    echo "== Installing Windows Qt ${QT_VERSION} (win64_mingw)..."
    aqt install-qt -O /cache/sdk/Qt -b "$QT_MIRROR" windows desktop "$QT_VERSION" win64_mingw \
        -m qthttpserver qtwebsockets qtmultimedia qtspeech qtshadertools qtimageformats
fi

# 3c. OpenSSL 3.0.16 Win64 (built with MinGW64 so zero vcruntime140.dll dependency; matches Qt6 TLS libcrypto-3-x64/libssl-3-x64)
if [[ ! -f "$SDK_PREFIX/.openssl-mingw-3.0.16" ]]; then
    echo "== Building OpenSSL 3.0.16 for Windows x64 (MinGW64)..."
    OPENSSL_TGZ="/cache/downloads/openssl-3.0.16.tar.gz"
    fetch "https://github.com/openssl/openssl/releases/download/openssl-3.0.16/openssl-3.0.16.tar.gz" \
        "$OPENSSL_TGZ" "57e03c50feab5d31b152af2b764f10379aecd8ee92f16c985983ce4a99f7ef86"
    rm -rf /work/tmp-openssl && mkdir -p /work/tmp-openssl
    tar -xzf "$OPENSSL_TGZ" -C /work/tmp-openssl
    (
        cd /work/tmp-openssl/openssl-3.0.16
        CC=x86_64-w64-mingw32-gcc-posix \
        AR=x86_64-w64-mingw32-ar \
        RANLIB=x86_64-w64-mingw32-ranlib \
        RC=x86_64-w64-mingw32-windres \
        ./Configure mingw64 \
            --prefix="$SDK_PREFIX" \
            --libdir=lib \
            --openssldir="$SDK_PREFIX/ssl" \
            shared no-tests
        make -j"$(nproc)"
        make install_sw
    )
    rm -rf /work/tmp-openssl
    touch "$SDK_PREFIX/.openssl-mingw-3.0.16"
fi

# 3d. libqrencode 4.1.1 (built shared with MinGW without libpng so no extra DLLs are needed)
if [[ ! -f "$SDK_PREFIX/lib/libqrencode.dll.a" || ! -f "$SDK_PREFIX/lib/pkgconfig/libqrencode.pc" ]]; then
    echo "== Building libqrencode 4.1.1 for Windows x64..."
    QR_TGZ="/cache/downloads/libqrencode-4.1.1.tar.gz"
    fetch "https://github.com/fukuchi/libqrencode/archive/refs/tags/v4.1.1.tar.gz" \
        "$QR_TGZ" "5385bc1b8c2f20f3b91d258bf8ccc8cf62023935df2d2676b5b67049f31a049c"
    rm -rf /work/tmp-qr && mkdir -p /work/tmp-qr
    tar -xzf "$QR_TGZ" -C /work/tmp-qr
    cmake -S /work/tmp-qr/libqrencode-4.1.1 -B /work/tmp-qr/build -G Ninja \
        -DCMAKE_SYSTEM_NAME=Windows -DCMAKE_SYSTEM_PROCESSOR=x86_64 \
        -DCMAKE_C_COMPILER=x86_64-w64-mingw32-gcc-posix \
        -DCMAKE_RC_COMPILER=x86_64-w64-mingw32-windres \
        -DCMAKE_POLICY_VERSION_MINIMUM=3.5 \
        -DCMAKE_BUILD_TYPE=Release \
        -DCMAKE_INSTALL_PREFIX="$SDK_PREFIX" \
        -DBUILD_SHARED_LIBS=ON -DWITHOUT_PNG=ON -DWITH_TOOLS=OFF -DWITH_TESTS=OFF
    cmake --build /work/tmp-qr/build
    cmake --install /work/tmp-qr/build
    cp -f "$SDK_PREFIX/lib"/*qrencode*.dll "$SDK_PREFIX/bin/" 2>/dev/null || true
    if [[ ! -f "$SDK_PREFIX/lib/pkgconfig/libqrencode.pc" ]]; then
        cat >"$SDK_PREFIX/lib/pkgconfig/libqrencode.pc" <<PCEOF
prefix=${SDK_PREFIX}
exec_prefix=\${prefix}
libdir=\${prefix}/lib
includedir=\${prefix}/include

Name: libqrencode
Description: A QR Code encoding library
Version: 4.1.1
Libs: -L\${libdir} -lqrencode
Cflags: -I\${includedir}
PCEOF
    fi
    rm -rf /work/tmp-qr
fi

# 3e. Catch2 v3.5.2 (for nexa_guard_obf_test.exe and optional nexa_tests.exe)
if [[ ! -f "$SDK_PREFIX/lib/cmake/Catch2/Catch2Config.cmake" ]]; then
    echo "== Building Catch2 3.5.2 for Windows x64..."
    CATCH_TGZ="/cache/downloads/Catch2-3.5.2.tar.gz"
    fetch "https://github.com/catchorg/Catch2/archive/refs/tags/v3.5.2.tar.gz" \
        "$CATCH_TGZ" "269543a49eb76f40b3f93ff231d4c24c27a7e16c90e47d2e45bcc564de470c6e"
    rm -rf /work/tmp-catch && mkdir -p /work/tmp-catch
    tar -xzf "$CATCH_TGZ" -C /work/tmp-catch
    cmake -S /work/tmp-catch/Catch2-3.5.2 -B /work/tmp-catch/build -G Ninja \
        -DCMAKE_SYSTEM_NAME=Windows -DCMAKE_SYSTEM_PROCESSOR=x86_64 \
        -DCMAKE_C_COMPILER=x86_64-w64-mingw32-gcc-posix \
        -DCMAKE_CXX_COMPILER=x86_64-w64-mingw32-g++-posix \
        -DCMAKE_RC_COMPILER=x86_64-w64-mingw32-windres \
        -DCMAKE_BUILD_TYPE=Release \
        -DCMAKE_INSTALL_PREFIX="$SDK_PREFIX" \
        -DCATCH_BUILD_TESTING=OFF -DCATCH_INSTALL_DOCS=OFF -DCATCH_INSTALL_EXTRAS=ON
    cmake --build /work/tmp-catch/build
    cmake --install /work/tmp-catch/build
    rm -rf /work/tmp-catch
fi

# 3f. bzip2 1.0.8 static library (for in-process .tar.bz2 unpacking without external tar.exe)
if [[ ! -f "$SDK_PREFIX/lib/libbz2.a" || ! -f "$SDK_PREFIX/include/bzlib.h" ]]; then
    echo "== Building bzip2 1.0.8 static library for Windows x64..."
    BZIP2_TGZ="/cache/downloads/bzip2-1.0.8.tar.gz"
    fetch "https://sourceware.org/pub/bzip2/bzip2-1.0.8.tar.gz" \
        "$BZIP2_TGZ" "ab5a03176ee106d3f0fa90e381da478ddae405918153cca248e682cd0c4a2269"
    rm -rf /work/tmp-bzip2 && mkdir -p /work/tmp-bzip2
    tar -xzf "$BZIP2_TGZ" -C /work/tmp-bzip2
    (
        cd /work/tmp-bzip2/bzip2-1.0.8
        for src in blocksort.c huffman.c crctable.c randtable.c compress.c decompress.c bzlib.c; do
            x86_64-w64-mingw32-gcc-posix -O2 -D_FILE_OFFSET_BITS=64 -c "$src" -o "${src%.c}.o"
        done
        x86_64-w64-mingw32-ar rcs "$SDK_PREFIX/lib/libbz2.a" \
            blocksort.o huffman.o crctable.o randtable.o compress.o decompress.o bzlib.o
        cp -f bzlib.h "$SDK_PREFIX/include/bzlib.h"
    )
    rm -rf /work/tmp-bzip2
fi

# ── 4. Configure and cross-compile Nexa Assistant ────────────────────────────────────────────────────────────
BUILD_DIR="/work/${BUILD_REL}"
mkdir -p "$BUILD_DIR"

cat >"$BUILD_DIR/mingw64-toolchain.cmake" <<EOF
set(CMAKE_SYSTEM_NAME Windows)
set(CMAKE_SYSTEM_PROCESSOR x86_64)

set(CMAKE_C_COMPILER x86_64-w64-mingw32-gcc-posix)
set(CMAKE_CXX_COMPILER x86_64-w64-mingw32-g++-posix)
set(CMAKE_RC_COMPILER x86_64-w64-mingw32-windres)

set(QT_HOST_PATH "${HOST_QT_DIR}" CACHE PATH "" FORCE)
set(QT_HOST_PATH_CMAKE_DIR "${HOST_QT_DIR}/lib/cmake" CACHE PATH "" FORCE)

set(CMAKE_FIND_ROOT_PATH "${QT_WIN_DIR}" "${SDK_PREFIX}")
set(CMAKE_PREFIX_PATH "${QT_WIN_DIR}" "${SDK_PREFIX}")

set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE BOTH)

set(OPENSSL_ROOT_DIR "${SDK_PREFIX}" CACHE PATH "" FORCE)
set(OPENSSL_INCLUDE_DIR "${SDK_PREFIX}/include" CACHE PATH "" FORCE)
set(OPENSSL_CRYPTO_LIBRARY "${SDK_PREFIX}/lib/libcrypto.dll.a" CACHE FILEPATH "" FORCE)
set(OPENSSL_SSL_LIBRARY "${SDK_PREFIX}/lib/libssl.dll.a" CACHE FILEPATH "" FORCE)
EOF

export PKG_CONFIG_LIBDIR="${SDK_PREFIX}/lib/pkgconfig"
export PKG_CONFIG_PATH="${SDK_PREFIX}/lib/pkgconfig"

if [[ "$CONFIGURE" -eq 1 || ! -f "$BUILD_DIR/build.ninja" ]]; then
    echo "== Configuring CMake for Windows x64..."
    cmake -S /src -B "$BUILD_DIR" -G Ninja \
        -DCMAKE_TOOLCHAIN_FILE="$BUILD_DIR/mingw64-toolchain.cmake" \
        -DCMAKE_BUILD_TYPE=Release \
        -DNEXA_PACKAGED=ON -DNEXA_BUILD_WHISPER=ON -DNEXA_BUILD_TESTS=ON \
        -DNEXA_BUILD_PHONE=OFF -DNEXA_BUILD_HELPER=OFF \
        -DNEXA_HARDEN_RELEASE=ON -DNEXA_OBFUSCATE_LICENSE=ON \
        -DGGML_NATIVE=OFF -DGGML_AVX=ON -DGGML_AVX2=ON -DGGML_FMA=ON -DGGML_F16C=ON
fi

TARGETS=(nexa_assistant nexa_guard_obf_test)
if [[ "$WITH_TESTS" -eq 1 ]]; then
    TARGETS+=(nexa_tests)
fi
echo "== Building Windows x64 targets: ${TARGETS[*]}..."
cmake --build "$BUILD_DIR" --target "${TARGETS[@]}" --parallel

# ── 5. Stage dist-win bundle, Qt plugins, OpenSSL, MinGW runtime, and speech engines ─────────────────────────
DIST_DIR="/work/dist-win"
PORTABLE_DIR="/work/portable-stage"
rm -rf "$DIST_DIR" "$PORTABLE_DIR"
mkdir -p "$DIST_DIR/engines/sherpa/lib" "$DIST_DIR/engines/piper"

APP_EXE="$BUILD_DIR/app/nexa-assistant.exe"
[[ -f "$APP_EXE" ]] || APP_EXE="$BUILD_DIR/nexa-assistant.exe"
[[ -f "$APP_EXE" ]] || { echo "nexa-assistant.exe not found under $BUILD_DIR" >&2; exit 1; }
cp "$APP_EXE" "$DIST_DIR/nexa-assistant.exe"
cp /src/README.md /src/THIRD_PARTY_NOTICES.md /src/LICENSE "$DIST_DIR/"
find "$BUILD_DIR" -name '*.dll' ! -path "$BUILD_DIR/tests/*" -exec cp --update=none {} "$DIST_DIR/" \;

# Qt6 plugins (Release only — exclude *d.dll debug variants if present)
QT_PLUGINS="${QT_WIN_DIR}/plugins"
for pdir in platforms styles tls imageformats iconengines multimedia texttospeech networkinformation; do
    if [[ -d "${QT_PLUGINS}/${pdir}" ]]; then
        mkdir -p "$DIST_DIR/$pdir"
        for dll in "${QT_PLUGINS}/${pdir}"/*.dll; do
            [[ -f "$dll" ]] || continue
            base="$(basename "$dll")"
            # Skip Qt debug plugin variants (*d.dll) when the release twin exists
            if [[ "$base" == *d.dll && -f "${QT_PLUGINS}/${pdir}/${base%d.dll}.dll" ]]; then
                continue
            fi
            cp --update=none "$dll" "$DIST_DIR/$pdir/"
        done
    fi
done

cp -f "$SDK_PREFIX/bin/openssl.exe" "$DIST_DIR/"
cp --update=none "$SDK_PREFIX/bin"/libssl-*.dll "$DIST_DIR/" 2>/dev/null || true
cp --update=none "$SDK_PREFIX/bin"/libcrypto-*.dll "$DIST_DIR/" 2>/dev/null || true
cp --update=none "$SDK_PREFIX/bin"/*qrencode*.dll "$SDK_PREFIX/lib"/*qrencode*.dll "$DIST_DIR/" 2>/dev/null || true

MINGW_GCC_DIR="$(dirname "$(x86_64-w64-mingw32-g++-posix -print-libgcc-file-name)")"
MINGW_SYS_LIB="/usr/x86_64-w64-mingw32/lib"
for rt in libstdc++-6.dll libgcc_s_seh-1.dll libwinpthread-1.dll; do
    for dir in "$MINGW_GCC_DIR" "$MINGW_SYS_LIB"; do
        if [[ -f "$dir/$rt" ]]; then
            cp -f "$dir/$rt" "$DIST_DIR/"
            break
        fi
    done
done

# Recursive DLL closure across Qt, SDK prefix, and MinGW runtime
SEARCH_DIRS=("$QT_WIN_DIR/bin" "$SDK_PREFIX/bin" "$SDK_PREFIX/lib" "$MINGW_GCC_DIR" "$MINGW_SYS_LIB")
for pass in 1 2 3 4 5; do
    added=0
    while IFS= read -r dll_name; do
        [[ -n "$dll_name" ]] || continue
        # Check if already staged (case-insensitive)
        if find "$DIST_DIR" -maxdepth 1 -iname "$dll_name" | grep -q .; then
            continue
        fi
        for sdir in "${SEARCH_DIRS[@]}"; do
            found="$(find "$sdir" -maxdepth 1 -iname "$dll_name" 2>/dev/null | head -1 || true)"
            if [[ -n "$found" ]]; then
                cp -L "$found" "$DIST_DIR/"
                added=$((added + 1))
                break
            fi
        done
    done < <(
        find "$DIST_DIR" -maxdepth 3 \( -name '*.exe' -o -name '*.dll' \) -print0 \
        | xargs -0 -n1 x86_64-w64-mingw32-objdump -p 2>/dev/null \
        | sed -n 's/^[[:space:]]*DLL Name:[[:space:]]*//p' | tr -d '\r' | sort -u
    )
    [[ $added -eq 0 ]] && break
done

test -f "$DIST_DIR/platforms/qwindows.dll" || { echo "qwindows.dll missing" >&2; exit 1; }
test -f "$DIST_DIR/platforms/qoffscreen.dll" || { echo "qoffscreen.dll missing" >&2; exit 1; }
test -n "$(find "$DIST_DIR/tls" -name '*.dll' 2>/dev/null)" || { echo "Qt TLS plugin missing" >&2; exit 1; }

# Mozilla CA roots so Qt6 OpenSSL HTTPS downloads work on Windows without relying on stub/stale Windows ROOT stores
mkdir -p "$DIST_DIR/certs"
cp -f /etc/ssl/certs/ca-certificates.crt "$DIST_DIR/certs/cacert.pem"
test -s "$DIST_DIR/certs/cacert.pem" || { echo "CA bundle missing" >&2; exit 1; }

# Verify zero unresolved non-OS DLLs across every staged binary
python3 - "$DIST_DIR" <<'PY'
import os, re, subprocess, sys
dist = sys.argv[1]
staged = {f.lower() for f in os.listdir(dist) if f.lower().endswith(".dll")}
sys_dlls = {
    "advapi32.dll", "authz.dll", "avrt.dll", "bcrypt.dll", "cabinet.dll", "cfgmgr32.dll",
    "comctl32.dll", "comdlg32.dll", "credui.dll", "crypt32.dll", "cryptbase.dll",
    "d2d1.dll", "d3d11.dll", "d3d12.dll", "d3d9.dll", "dbghelp.dll", "dnsapi.dll",
    "dwmapi.dll", "dwrite.dll", "dxgi.dll", "dxva2.dll", "evr.dll", "gdi32.dll", "hid.dll",
    "httpapi.dll", "imm32.dll", "iphlpapi.dll", "kernel32.dll", "ksuser.dll",
    "mf.dll", "mfplat.dll", "mfreadwrite.dll", "mfuuid.dll", "mpr.dll", "mscms.dll",
    "msvcrt.dll", "ncrypt.dll", "netapi32.dll", "normaliz.dll", "ntdll.dll", "ole32.dll",
    "oleaut32.dll", "opengl32.dll", "powrprof.dll", "propsys.dll", "psapi.dll",
    "rpcrt4.dll", "sapi.dll", "secur32.dll", "setupapi.dll", "shcore.dll",
    "shell32.dll", "shlwapi.dll", "strmiids.dll", "ucrtbase.dll", "urlmon.dll",
    "user32.dll", "userenv.dll", "usp10.dll", "uxtheme.dll", "version.dll",
    "winhttp.dll", "wininet.dll", "winmm.dll", "winspool.drv", "wintrust.dll",
    "wmcodecdspuuid.dll", "ws2_32.dll", "wtsapi32.dll",
}
missing = {}
for root, _, files in os.walk(dist):
    if "/engines/" in root:
        continue
    for fn in files:
        if not fn.lower().endswith((".exe", ".dll")):
            continue
        p = os.path.join(root, fn)
        out = subprocess.check_output(["x86_64-w64-mingw32-objdump", "-p", p], text=True, errors="replace")
        for line in out.splitlines():
            m = re.match(r"^\s*DLL Name:\s*(\S+)", line)
            if not m:
                continue
            dep = m.group(1).lower()
            if dep in staged or dep in sys_dlls or dep.startswith("api-ms-win-"):
                continue
            missing.setdefault(dep, []).append(os.path.relpath(p, dist))
if missing:
    for dep, refs in sorted(missing.items()):
        print(f"MISSING DLL {dep} <- {', '.join(refs[:5])}", file=sys.stderr)
    sys.exit(1)
print(f"== DLL closure OK ({len(staged)} staged DLLs, 0 unresolved non-system dependencies)")
PY

# Pinned Windows speech engines (sherpa-onnx -MT- needs zero VC++ Redistributable DLLs)
SHERPA_WIN_URL="https://github.com/k2-fsa/sherpa-onnx/releases/download/v2.0.1/sherpa-onnx-v2.0.1-win-x64-shared-MT-Release-lib.tar.bz2"
SHERPA_WIN_SHA256="afa4de3ca4ab0afd53bb4aab40d28ee15608364b549ffc0fe0caf6489bfc39a5"
SHERPA_WIN_TOP="sherpa-onnx-v2.0.1-win-x64-shared-MT-Release-lib"
PIPER_WIN_URL="https://github.com/rhasspy/piper/releases/download/2023.11.14-2/piper_windows_amd64.zip"
PIPER_WIN_SHA256="f3c58906402b24f3a96d92145f58acba6d86c9b5db896d207f78dc80811efcea"

fetch "$SHERPA_WIN_URL" "/cache/downloads/$(basename "$SHERPA_WIN_URL")" "$SHERPA_WIN_SHA256"
rm -rf "/work/$SHERPA_WIN_TOP"
tar -xjf "/cache/downloads/$(basename "$SHERPA_WIN_URL")" -C /work
cp "/work/$SHERPA_WIN_TOP"/lib/*.dll "$DIST_DIR/engines/sherpa/lib/"
rm -rf "/work/$SHERPA_WIN_TOP"
test -f "$DIST_DIR/engines/sherpa/lib/sherpa-onnx-c-api.dll"

fetch "$PIPER_WIN_URL" "/cache/downloads/$(basename "$PIPER_WIN_URL")" "$PIPER_WIN_SHA256"
rm -rf /work/piper-unpack
unzip -q "/cache/downloads/$(basename "$PIPER_WIN_URL")" -d /work/piper-unpack
cp -a /work/piper-unpack/piper/. "$DIST_DIR/engines/piper/"
rm -rf /work/piper-unpack "$DIST_DIR/engines/piper/pkgconfig"
test -f "$DIST_DIR/engines/piper/piper.exe"
test -d "$DIST_DIR/engines/piper/espeak-ng-data"

# ── 6. Wine smoke tests (nexa_guard_obf_test.exe + nexa-assistant.exe --version) ─────────────────────────────
echo "== Running Wine smoke verification..."
export PATH="/usr/lib/wine:$PATH"
WINE_BIN="$(command -v wine64 || command -v wine || echo /usr/lib/wine/wine64)"
test -x "$WINE_BIN" || { echo "wine64 executable not found" >&2; exit 1; }
wineboot --init >/dev/null 2>&1 || true
WINE_TEST_DIR="/work/wine-smoke"
rm -rf "$WINE_TEST_DIR" && mkdir -p "$WINE_TEST_DIR"
OBF_EXE="$BUILD_DIR/tests/nexa_guard_obf_test.exe"
[[ -f "$OBF_EXE" ]] || OBF_EXE="$BUILD_DIR/nexa_guard_obf_test.exe"
[[ -f "$OBF_EXE" ]] || { echo "nexa_guard_obf_test.exe not found under $BUILD_DIR" >&2; exit 1; }
cp "$OBF_EXE" "$WINE_TEST_DIR/nexa_guard_obf_test.exe"
cp --update=none "$DIST_DIR"/*.dll "$WINE_TEST_DIR/"
cp -a "$DIST_DIR/platforms" "$WINE_TEST_DIR/"
(cd "$WINE_TEST_DIR" && QT_QPA_PLATFORM=offscreen "$WINE_BIN" ./nexa_guard_obf_test.exe)
rm -rf "$WINE_TEST_DIR"

VER_OUT="$(cd "$DIST_DIR" && QT_QPA_PLATFORM=offscreen "$WINE_BIN" ./nexa-assistant.exe --version | tr -d '\r')"
echo "== Wine --version output: $VER_OUT"
echo "$VER_OUT" | grep -q "nexa-assistant ${NEXA_VERSION}" || {
    echo "Unexpected --version output: $VER_OUT" >&2
    exit 1
}

# ── 7. Optional Authenticode signing & NSIS / portable packaging ─────────────────────────────────────────────
SIGN_CERT=""
if [[ -n "${WINDOWS_CERT_P12:-}" ]]; then
    SIGN_CERT="/work/nexa-sign.p12"
    if [[ -f "$WINDOWS_CERT_P12" ]]; then
        cp "$WINDOWS_CERT_P12" "$SIGN_CERT"
    else
        printf '%s' "$WINDOWS_CERT_P12" | base64 -d > "$SIGN_CERT"
    fi
fi

sign_pe() {
    local target="$1"
    [[ -n "$SIGN_CERT" ]] || return 0
    echo "== Authenticode signing $(basename "$target") with osslsigncode..."
    local tmp="${target}.signed"
    osslsigncode sign \
        -pkcs12 "$SIGN_CERT" \
        -pass "${WINDOWS_CERT_PASSWORD:-}" \
        -h sha256 \
        -t http://timestamp.digicert.com \
        -in "$target" -out "$tmp"
    mv "$tmp" "$target"
}

sign_pe "$DIST_DIR/nexa-assistant.exe"

SETUP_EXE="/out/nexa-assistant-${NEXA_VERSION}-win64-setup.exe"
PORTABLE_ZIP="/out/nexa-assistant-${NEXA_VERSION}-win64-portable.zip"
rm -f "$SETUP_EXE" "$PORTABLE_ZIP"

# Copy packaging/ into a writable work dir so makensis works cleanly with read-only /src
rm -rf /work/pkg-nsi && cp -a /src/packaging /work/pkg-nsi
makensis -DNEXA_VERSION="$NEXA_VERSION" -DDIST_DIR="$DIST_DIR" -DOUT_FILE="$SETUP_EXE" /work/pkg-nsi/installer.nsi
rm -rf /work/pkg-nsi

sign_pe "$SETUP_EXE"
rm -f "$SIGN_CERT"

mkdir -p "$PORTABLE_DIR"
cp -a "$DIST_DIR/." "$PORTABLE_DIR/"
printf '# Remove this file to store Nexa Assistant data in AppData instead of next to the executable.\n' > "$PORTABLE_DIR/portable.txt"
(cd "$PORTABLE_DIR" && zip -q -r "$PORTABLE_ZIP" .)
rm -rf "$PORTABLE_DIR" "$DIST_DIR"

# Verify VS_FIXEDFILEINFO inside SETUP_EXE matches NEXA_VERSION
python3 - "$SETUP_EXE" "$NEXA_VERSION" <<'PY'
import struct, sys
path, expected = sys.argv[1], sys.argv[2]
sig = struct.pack("<I", 0xfeef04bd)
with open(path, "rb") as f:
    data = f.read()
idx = data.find(sig)
assert idx >= 0 and idx + 24 <= len(data), "No VS_FIXEDFILEINFO found in installer"
pms, pls = struct.unpack_from("<II", data, idx + 16)
parts = [(pms >> 16) & 0xffff, pms & 0xffff, (pls >> 16) & 0xffff, pls & 0xffff]
while len(parts) > 3 and parts[-1] == 0:
    parts.pop()
ver = ".".join(str(x) for x in parts)
assert ver == expected, f"PE product version {ver} != {expected}"
print(f"== Verified NSIS PE ProductVersion: {ver}")
PY

ls -lh "$SETUP_EXE" "$PORTABLE_ZIP"
CONTAINER_EOF

echo "== Windows x64 build complete:"
ls -lh "$OUT/nexa-assistant-${VERSION}-win64-setup.exe" "$OUT/nexa-assistant-${VERSION}-win64-portable.zip"
sha256sum "$OUT/nexa-assistant-${VERSION}-win64-setup.exe" "$OUT/nexa-assistant-${VERSION}-win64-portable.zip"
