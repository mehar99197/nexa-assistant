#!/usr/bin/env bash
# Builds the Ubuntu 24.04 (glibc 2.39) release .deb of Nexa Assistant locally in Docker,
# mirroring the "Build, test, package (Ubuntu 24.04)" job in .github/workflows/build.yml.
#
#   scripts/build-deb-docker.sh [--out DIR] [--jobs N] [--skip-configure] [--with-tests] [--prep-only] [--rebuild-image]
#
# Why: building scripts/build-deb.sh directly on a rolling distro (Kali / Debian sid) links
# against a newer glibc (e.g. 2.43), so the .deb cannot install on Ubuntu 24.04 / Debian 13.
# This script builds inside an ubuntu:24.04 container (`nexa-deb-builder:24.04` from
# packaging/docker/deb-builder.Dockerfile) as the invoking user (--user $(id -u):$(id -g)),
# mounts the repo read-only, mounts ~/Qt/6.8.3/gcc_64 read-only when available (falling back
# to aqtinstall into the cache otherwise), builds polkit-qt-1 into ~/.cache/nexa/deb-builder,
# compiles out-of-tree with CI's release/hardening/GGML flags (tests off and 4 parallel jobs
# by default), invokes scripts/build-deb.sh --skip-configure, and prints the package's Depends.
#
# Requires on host: docker (and network on first run to fetch polkit-qt-1, whisper.cpp,
# linuxdeploy, sherpa-onnx and Piper if not already cached).
# Optional env vars:
#   NEXA_DEB_CACHE   persistent cache root (default ~/.cache/nexa/deb-builder)
#   NEXA_DEB_IMAGE   Docker image tag (default nexa-deb-builder:24.04)
#   NEXA_BUILD_JOBS  parallel compile jobs (default 4)
#   QT_HOST_DIR      host Linux Qt 6.8.3 directory (default ~/Qt/6.8.3/gcc_64)
#   QT_MIRROR        aqt/Qt mirror URL if host Qt is absent (default https://mirror.maeen.sa/qtproject)
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
VERSION="$(sed -n 's/^\s*VERSION \([0-9][0-9.]*\).*/\1/p' "$ROOT/CMakeLists.txt" | head -1)"
[[ -n "$VERSION" ]] || { echo "could not read project version from CMakeLists.txt" >&2; exit 1; }

OUT="$HOME/nexa-release-${VERSION}"
JOBS="${NEXA_BUILD_JOBS:-4}"
CONFIGURE=1
WITH_TESTS=0
PREP_ONLY=0
REBUILD_IMAGE=0

while [[ $# -gt 0 ]]; do
    case "$1" in
        --out)
            [[ $# -ge 2 ]] || { echo "--out requires a directory" >&2; exit 2; }
            OUT="$2"; shift 2 ;;
        --jobs)
            [[ $# -ge 2 ]] || { echo "--jobs requires a positive integer" >&2; exit 2; }
            JOBS="$2"; shift 2 ;;
        --skip-configure) CONFIGURE=0; shift ;;
        --with-tests) WITH_TESTS=1; shift ;;
        --prep-only) PREP_ONLY=1; shift ;;
        --rebuild-image) REBUILD_IMAGE=1; shift ;;
        -h|--help)
            sed -n '2,23p' "${BASH_SOURCE[0]}"
            exit 0
            ;;
        *) echo "unknown option $1" >&2; exit 2 ;;
    esac
done

[[ "$JOBS" =~ ^[1-9][0-9]*$ ]] || { echo "invalid --jobs value: $JOBS" >&2; exit 2; }
command -v docker >/dev/null 2>&1 || { echo "docker is required" >&2; exit 1; }

# ── Pins (mirrored from .github/workflows/build.yml) ─────────────────────────────────────────────────────────
QT_VERSION="6.8.3"
POLKIT_QT_VERSION="0.201.1"
POLKIT_QT_SHA256="95d8e2cae530c546d9437459deb8a1bea38d572f0f9772cc2860dc143637f256"

CACHE_DIR="${NEXA_DEB_CACHE:-${XDG_CACHE_HOME:-$HOME/.cache}/nexa/deb-builder}"
DL_CACHE="${XDG_CACHE_HOME:-$HOME/.cache}/nexa/downloads"
BUILDER_IMAGE="${NEXA_DEB_IMAGE:-nexa-deb-builder:24.04}"
QT_HOST_DIR="${QT_HOST_DIR:-$HOME/Qt/${QT_VERSION}/gcc_64}"
QT_MIRROR="${QT_MIRROR:-https://mirror.maeen.sa/qtproject}"
DOCKERFILE="$ROOT/packaging/docker/deb-builder.Dockerfile"

[[ -f "$DOCKERFILE" ]] || { echo "missing Dockerfile: $DOCKERFILE" >&2; exit 1; }

echo "== Nexa Assistant $VERSION (Ubuntu 24.04 Docker .deb build, jobs=$JOBS)"

# ── 1. Ensure Docker builder image is up to date ─────────────────────────────────────────────────────────────
DOCKERFILE_HASH="$(sha256sum "$DOCKERFILE" | awk '{print $1}')"
CURRENT_HASH="$(docker image inspect "$BUILDER_IMAGE" --format '{{index .Config.Labels "nexa.dockerfile.hash"}}' 2>/dev/null || true)"
if [[ "$REBUILD_IMAGE" -eq 1 || "$CURRENT_HASH" != "$DOCKERFILE_HASH" ]]; then
    echo "== Building Docker image $BUILDER_IMAGE from packaging/docker/deb-builder.Dockerfile..."
    docker build \
        -f "$DOCKERFILE" \
        --build-arg "DOCKERFILE_HASH=$DOCKERFILE_HASH" \
        -t "$BUILDER_IMAGE" \
        "$ROOT/packaging/docker"
fi

# ── 2. Prepare host cache dirs as invoking user (prevents root-owned bind-mount dirs) ────────────────────────
mkdir -p \
    "$DL_CACHE" \
    "$CACHE_DIR/home" \
    "$CACHE_DIR/polkit-qt6" \
    "$CACHE_DIR/build" \
    "$CACHE_DIR/deb-work" \
    "$CACHE_DIR/xdg-cache/nexa/downloads" \
    "$CACHE_DIR/qt"

HAVE_HOST_QT=0
if [[ -x "$QT_HOST_DIR/bin/qmake6" || -x "$QT_HOST_DIR/bin/qmake" ]] \
    && [[ -d "$QT_HOST_DIR/lib/cmake/Qt6HttpServer" ]] \
    && [[ -d "$QT_HOST_DIR/lib/cmake/Qt6WebSockets" ]] \
    && [[ -d "$QT_HOST_DIR/lib/cmake/Qt6Multimedia" ]] \
    && [[ -d "$QT_HOST_DIR/lib/cmake/Qt6TextToSpeech" ]]; then
    HAVE_HOST_QT=1
    echo "== Mounting host Qt $QT_VERSION read-only from $QT_HOST_DIR"
else
    echo "== Host Qt $QT_VERSION not complete at $QT_HOST_DIR; will install via aqt into $CACHE_DIR/qt"
fi

DOCKER_ARGS=(
    --rm
    --user "$(id -u):$(id -g)"
    -e "HOME=/work/home"
    -e "XDG_CACHE_HOME=/work/xdg-cache"
    -e "NEXA_DEB_WORK=/work/deb-work"
    -e "CMAKE_BUILD_PARALLEL_LEVEL=$JOBS"
    -e "NEXA_VERSION=$VERSION"
    -e "QT_VERSION=$QT_VERSION"
    -e "QT_MIRROR=$QT_MIRROR"
    -e "HAVE_HOST_QT=$HAVE_HOST_QT"
    -e "POLKIT_QT_VERSION=$POLKIT_QT_VERSION"
    -e "POLKIT_QT_SHA256=$POLKIT_QT_SHA256"
    -e "JOBS=$JOBS"
    -e "CONFIGURE=$CONFIGURE"
    -e "WITH_TESTS=$WITH_TESTS"
    -e "PREP_ONLY=$PREP_ONLY"
    -v "$ROOT:/src:ro"
    -v "$CACHE_DIR:/work"
    -v "$DL_CACHE:/work/xdg-cache/nexa/downloads"
    -w /work
)

if [[ "$PREP_ONLY" -eq 0 ]]; then
    mkdir -p "$OUT"
    OUT="$(cd "$OUT" && pwd)"
    DOCKER_ARGS+=(-v "$OUT:/out")
fi

if [[ "$HAVE_HOST_QT" -eq 1 ]]; then
    DOCKER_ARGS+=(-v "$QT_HOST_DIR:/opt/qt6:ro")
fi

# ── 3. Build polkit-qt-1, compile Nexa Assistant, and package the .deb inside Ubuntu 24.04 ──────────────────
docker run -i "${DOCKER_ARGS[@]}" "$BUILDER_IMAGE" bash -s <<'CONTAINER_EOF'
set -euo pipefail

QT_DIR="/opt/qt6"
if [[ "$HAVE_HOST_QT" != "1" ]]; then
    QT_DIR="/work/qt/${QT_VERSION}/gcc_64"
    if [[ ! -x "$QT_DIR/bin/qmake6" && ! -x "$QT_DIR/bin/qmake" ]] \
        || [[ ! -d "$QT_DIR/lib/cmake/Qt6HttpServer" ]] \
        || [[ ! -d "$QT_DIR/lib/cmake/Qt6WebSockets" ]] \
        || [[ ! -d "$QT_DIR/lib/cmake/Qt6Multimedia" ]] \
        || [[ ! -d "$QT_DIR/lib/cmake/Qt6TextToSpeech" ]]; then
        echo "== Installing Qt ${QT_VERSION} (linux_gcc_64) via aqtinstall..."
        aqt install-qt -O /work/qt -b "$QT_MIRROR" linux desktop "$QT_VERSION" linux_gcc_64 \
            -m qthttpserver qtwebsockets qtmultimedia qtspeech
    fi
fi

POLKIT_PREFIX="/work/polkit-qt6"
export PATH="$QT_DIR/bin:$PATH"
export QMAKE="$(command -v qmake6 || command -v qmake || true)"
[[ -n "$QMAKE" ]] || { echo "qmake6 not found under $QT_DIR/bin" >&2; exit 1; }
export CMAKE_PREFIX_PATH="$QT_DIR:$POLKIT_PREFIX${CMAKE_PREFIX_PATH:+:$CMAKE_PREFIX_PATH}"
export LD_LIBRARY_PATH="$POLKIT_PREFIX/lib:$POLKIT_PREFIX/lib/x86_64-linux-gnu:$QT_DIR/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
export PKG_CONFIG_PATH="$POLKIT_PREFIX/lib/pkgconfig:$POLKIT_PREFIX/lib/x86_64-linux-gnu/pkgconfig:$QT_DIR/lib/pkgconfig${PKG_CONFIG_PATH:+:$PKG_CONFIG_PATH}"

echo "== Using Qt $("$QMAKE" -query QT_VERSION) at $QT_DIR"

# 3a. Build polkit-qt-1 from source into the persistent cache prefix (replaces CI's /usr/local root install)
POLKIT_MARKER="$POLKIT_PREFIX/.polkit-qt-1-${POLKIT_QT_VERSION}"
if [[ ! -f "$POLKIT_MARKER" ]] || ! find "$POLKIT_PREFIX" -name 'libpolkit-qt6-core-1.so*' | grep -q .; then
    echo "== Building polkit-qt-1 ${POLKIT_QT_VERSION} into $POLKIT_PREFIX..."
    POLKIT_TARBALL="/work/xdg-cache/nexa/downloads/polkit-qt-1-${POLKIT_QT_VERSION}.tar.xz"
    if [[ ! -f "$POLKIT_TARBALL" ]]; then
        curl -fsSL --retry 3 -o "${POLKIT_TARBALL}.part" \
            "https://download.kde.org/stable/polkit-qt-1/polkit-qt-1-${POLKIT_QT_VERSION}.tar.xz"
        mv "${POLKIT_TARBALL}.part" "$POLKIT_TARBALL"
    fi
    echo "${POLKIT_QT_SHA256}  ${POLKIT_TARBALL}" | sha256sum --check --quiet - || {
        rm -f "$POLKIT_TARBALL"
        echo "checksum mismatch for polkit-qt-1-${POLKIT_QT_VERSION}.tar.xz" >&2
        exit 1
    }
    rm -rf /work/tmp-polkit && mkdir -p /work/tmp-polkit
    trap 'rm -rf /work/tmp-polkit' EXIT
    tar -xJf "$POLKIT_TARBALL" -C /work/tmp-polkit
    cmake -S "/work/tmp-polkit/polkit-qt-1-${POLKIT_QT_VERSION}" -B /work/tmp-polkit/build -G Ninja \
        -DQT_MAJOR_VERSION=6 -DCMAKE_BUILD_TYPE=Release \
        -DCMAKE_INSTALL_PREFIX="$POLKIT_PREFIX" \
        -DBUILD_TESTING=OFF -DBUILD_EXAMPLES=OFF
    cmake --build /work/tmp-polkit/build --parallel "$JOBS"
    cmake --install /work/tmp-polkit/build
    rm -rf /work/tmp-polkit
    trap - EXIT
    find "$POLKIT_PREFIX" -name 'libpolkit-qt6-core-1.so*' | grep -q . || {
        echo "libpolkit-qt6-core-1 not found under $POLKIT_PREFIX after install" >&2
        exit 1
    }
    touch "$POLKIT_MARKER"
else
    echo "== Reusing cached polkit-qt-1 ${POLKIT_QT_VERSION} in $POLKIT_PREFIX"
fi

if [[ "$PREP_ONLY" -eq 1 ]]; then
    echo "== Prep complete (image + polkit-qt-1 ready)."
    exit 0
fi

# 3b. Configure and build Nexa Assistant with CI's exact release flags (out-of-tree under /work/build)
BUILD_DIR="/work/build"
TEST_FLAG="OFF"
if [[ "$WITH_TESTS" -eq 1 ]]; then
    TEST_FLAG="ON"
fi

if [[ "$CONFIGURE" -eq 1 || ! -f "$BUILD_DIR/build.ninja" ]]; then
    echo "== Configuring Nexa Assistant (NEXA_BUILD_TESTS=$TEST_FLAG)..."
    cmake -S /src -B "$BUILD_DIR" -G Ninja \
        -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX=/usr \
        -DNEXA_PACKAGED=ON -DNEXA_ENGINE_DIR=/usr/lib/nexa-assistant \
        -DNEXA_BUILD_WHISPER=ON -DNEXA_BUILD_TESTS="$TEST_FLAG" -DNEXA_BUILD_PHONE=OFF \
        -DNEXA_HARDEN_RELEASE=ON -DNEXA_OBFUSCATE_LICENSE=ON \
        -DGGML_NATIVE=OFF -DGGML_AVX=ON -DGGML_AVX2=ON -DGGML_FMA=ON -DGGML_F16C=ON
fi

echo "== Building Nexa Assistant ($JOBS parallel jobs)..."
cmake --build "$BUILD_DIR" --parallel "$JOBS"

if [[ "$WITH_TESTS" -eq 1 ]]; then
    echo "== Running unit tests (offscreen, dbus-run-session)..."
    export QT_QPA_PLATFORM=offscreen
    dbus-run-session -- ctest --test-dir "$BUILD_DIR" --output-on-failure --timeout 300
    "$BUILD_DIR/tests/nexa_guard_obf_test"
fi

# 3c. Package using scripts/build-deb.sh (same path as CI)
echo "== Packaging .deb with scripts/build-deb.sh..."
/src/scripts/build-deb.sh --build-dir "$BUILD_DIR" --out /out --skip-configure
CONTAINER_EOF

if [[ "$PREP_ONLY" -eq 1 ]]; then
    exit 0
fi

DEB="$OUT/nexa-assistant_${VERSION}_amd64.deb"
[[ -f "$DEB" ]] || { echo "expected package not found: $DEB" >&2; exit 1; }

echo "== Package metadata ($DEB):"
if command -v dpkg-deb >/dev/null 2>&1; then
    dpkg-deb -f "$DEB" Version Depends
else
    docker run --rm -v "$OUT:/out:ro" "$BUILDER_IMAGE" \
        dpkg-deb -f "/out/$(basename "$DEB")" Version Depends
fi
