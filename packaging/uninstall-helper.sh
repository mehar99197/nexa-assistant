#!/usr/bin/env bash
# Removes nexa-helper and everything install-helper.sh put in place, so Nexa is left with no
# root-privileged part at all.
#
#   sudo ./packaging/uninstall-helper.sh
set -euo pipefail

if [[ "${EUID}" -ne 0 ]]; then
    echo "Removing system files needs root:" >&2
    echo "    sudo $0" >&2
    exit 1
fi

FILES=(
    /usr/local/libexec/nexa-helper
    /usr/share/dbus-1/system-services/org.nexa.Helper.service
    /etc/dbus-1/system.d/org.nexa.Helper.conf
    /usr/share/polkit-1/actions/org.nexa.helper.policy
    /etc/systemd/system/nexa-helper.service
)

# Stop it first, or a running daemon keeps the name until it idles out.
systemctl stop nexa-helper.service 2>/dev/null || true

kept_any=0
for file in "${FILES[@]}"; do
    if [[ ! -e "$file" && ! -L "$file" ]]; then
        continue
    fi
    if command -v dpkg >/dev/null 2>&1 && owner="$(dpkg -S "$file" 2>/dev/null)"; then
        owner="${owner%%$'\n'*}"
        pkg="${owner%%: *}"
        echo "kept $file (belongs to $pkg)"
        kept_any=1
        continue
    fi
    rm -f "$file"
    echo "Removed $file"
done

# Where the helper kept the fact that a login had given it a password.
if [[ -d /run/nexa-helper ]]; then
    rm -rf /run/nexa-helper
    echo "Removed /run/nexa-helper"
fi

systemctl daemon-reload
systemctl reload dbus 2>/dev/null || true

if pgrep -x nexa-helper >/dev/null; then
    echo "A nexa-helper process is still running; stopping it." >&2
    pkill -x nexa-helper || true
fi

echo
if [[ "$kept_any" -ne 0 ]]; then
    echo "Removed the source-built helper files and kept the package-owned files above."
    echo "To remove the packaged helper too, remove the nexa-assistant package."
else
    echo "The root helper is gone. Nexa keeps working, but can no longer run commands as root,"
    echo "and on Wayland it can no longer type or click."
fi
