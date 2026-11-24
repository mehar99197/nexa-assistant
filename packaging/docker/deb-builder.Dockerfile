# Ubuntu 24.04 (glibc 2.39) builder image for Nexa Assistant Linux .deb packages.
# Mirrors .github/workflows/build.yml ("Build, test, package (Ubuntu 24.04)").
# Built and used by scripts/build-deb-docker.sh.
FROM ubuntu:24.04

ENV DEBIAN_FRONTEND=noninteractive

# Base compiler/TLS packages pre-installed on GitHub Actions ubuntu-24.04 runners (absent from
# minimal ubuntu:24.04), Wayland/Xrandr runtime libs needed by Qt 6.8.3's bundled plugins, the
# exact apt package list from .github/workflows/build.yml, and python3/venv for fallback aqtinstall.
RUN apt-get update -qq && apt-get install -y -qq --no-install-recommends \
    build-essential ca-certificates libssl-dev \
    libwayland-cursor0 libwayland-egl1 libxrandr2 \
    cmake ninja-build pkg-config patchelf file dpkg-dev curl bzip2 xz-utils \
    libxkbcommon-dev libxkbcommon-x11-dev libqrencode-dev libx11-dev libxtst-dev \
    libpolkit-gobject-1-dev libpolkit-agent-1-dev extra-cmake-modules libglib2.0-dev \
    libgl-dev libegl-dev libfontconfig-dev libfreetype-dev libharfbuzz-dev \
    libxcb-cursor0 libxcb-icccm4 libxcb-image0 libxcb-keysyms1 libxcb-render-util0 \
    libxcb-xinerama0 libxcb-xkb1 libxcb-shape0 libxcb-randr0 libxcb-util1 \
    libasound2-dev libpulse-dev libspeechd-dev dbus dbus-x11 adb catch2 \
    python3 python3-pip python3-venv \
    && rm -rf /var/lib/apt/lists/*

# Fallback aqtinstall for hosts without ~/Qt/6.8.3/gcc_64 mounted in.
RUN python3 -m venv /opt/aqt-venv \
    && /opt/aqt-venv/bin/pip install --no-cache-dir aqtinstall==3.3.0 \
    && ln -s /opt/aqt-venv/bin/aqt /usr/local/bin/aqt

ARG DOCKERFILE_HASH=unknown
LABEL nexa.dockerfile.hash="${DOCKERFILE_HASH}"
