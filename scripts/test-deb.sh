#!/usr/bin/env bash
# Installs a built package in a clean Ubuntu 24.04 container and runs it: the version, a fast-path request with a
# screenshot (offscreen, no session bus, no config), the helper's own version. What scripts/build-deb.sh made is
# only trusted once this passes.
#
#   scripts/test-deb.sh dist/nexa-assistant_1.0.0_amd64.deb
set -euo pipefail

DEB="${1:-}"
[[ -f "$DEB" ]] || { echo "usage: scripts/test-deb.sh <package.deb>" >&2; exit 2; }
DIR="$(cd "$(dirname "$DEB")" && pwd)"
NAME="$(basename "$DEB")"
IMAGE="${NEXA_TEST_IMAGE:-ubuntu:24.04}"

docker run --rm -v "$DIR:/pkg:ro" "$IMAGE" bash -euxc "
    export DEBIAN_FRONTEND=noninteractive
    apt-get update -qq
    apt-get install -y -qq /pkg/$NAME >/dev/null
    nexa-assistant --version
    /usr/libexec/nexa-assistant/nexa-helper --version
    test -f /usr/share/dbus-1/system-services/org.nexa.Helper.service
    grep -q '^Exec=/usr/libexec/nexa-assistant/nexa-helper' /usr/share/dbus-1/system-services/org.nexa.Helper.service
    test -f /usr/lib/nexa-assistant/sherpa/lib/libsherpa-onnx-c-api.so
    test -x /usr/lib/nexa-assistant/piper/piper
    # The engine folder compiled in, as the C string itself (NUL-terminated): the embedded qt.conf's comment also
    # mentions /usr/lib/nexa-assistant/plugins, so a plain substring match passed even on a binary looking elsewhere.
    grep -a -q -P '/usr/lib/nexa-assistant\\x00' /usr/bin/nexa-assistant
    if grep -a -qF '/usr/lib/x86_64-linux-gnu/nexa-assistant' /usr/bin/nexa-assistant; then
        echo 'the binary looks for the speech engines in the multiarch lib folder' >&2; exit 1
    fi
    # The helper's unit where systemd reads it, and nothing of the package's in the multiarch systemd folder
    # (the folder itself exists: systemd keeps libsystemd-shared there).
    test -f /usr/lib/systemd/system/nexa-helper.service
    if dpkg -L nexa-assistant | grep '^/usr/lib/x86_64-linux-gnu/systemd'; then
        echo 'the package installs files under /usr/lib/x86_64-linux-gnu/systemd, which systemd never reads' >&2; exit 1
    fi
    # OpenSSL (libcrypto/libssl) must come from the host so Qt's runtime-dlopened libssl.so.3 always matches
    # libcrypto.so.3 across OpenSSL 3.0–3.6+ distros (bundling libcrypto.so.3 alone breaks TLS on OpenSSL >= 3.3).
    if find /usr/lib/nexa-assistant/lib -maxdepth 1 \( -name 'libcrypto.so*' -o -name 'libssl.so*' \) | grep -q .; then
        echo 'libcrypto/libssl must not be bundled in /usr/lib/nexa-assistant/lib' >&2; exit 1
    fi
    test -f /usr/lib/nexa-assistant/plugins/tls/libqopensslbackend.so
    mkdir -p /tmp/xdg && chmod 0700 /tmp/xdg
    export XDG_RUNTIME_DIR=/tmp/xdg QT_QPA_PLATFORM=offscreen HOME=/root LANG=C.UTF-8
    timeout 120 nexa-assistant --new-instance --ask 'run uname -sr' --screenshot /tmp/shot.png
    test -s /tmp/shot.png
    echo 'package OK'
"
