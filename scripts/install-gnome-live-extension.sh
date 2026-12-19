#!/usr/bin/env bash
set -euo pipefail

UUID="nexa-live@nexa.org"
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
SRC_DIR="${SCRIPT_DIR}/../packaging/gnome-extension/${UUID}"
DEST_DIR="${HOME}/.local/share/gnome-shell/extensions/${UUID}"

if [[ "${1:-}" == "--uninstall" ]]; then
    gnome-extensions disable "${UUID}" 2>/dev/null || true
    rm -rf "${DEST_DIR}"
    echo "Removed GNOME Shell extension ${UUID}."
    exit 0
fi

mkdir -p "${DEST_DIR}"
cp -f "${SRC_DIR}/metadata.json" "${SRC_DIR}/extension.js" "${DEST_DIR}/"
echo "Installed ${UUID} -> ${DEST_DIR}"

if command -v gnome-extensions >/dev/null 2>&1; then
    if gnome-extensions enable "${UUID}" 2>/dev/null; then
        echo "Enabled ${UUID}."
    else
        # Pre-register in enabled-extensions so GNOME Shell activates it automatically on next login.
        if command -v gsettings >/dev/null 2>&1; then
            CURRENT="$(gsettings get org.gnome.shell enabled-extensions 2>/dev/null || echo '[]')"
            if [[ "${CURRENT}" != *"${UUID}"* ]]; then
                UPDATED="$(python3 -c "import ast, sys; xs = ast.literal_eval(sys.argv[1]); xs.append(sys.argv[2]); print(xs)" "${CURRENT}" "${UUID}" 2>/dev/null || true)"
                if [[ -n "${UPDATED}" ]]; then
                    gsettings set org.gnome.shell enabled-extensions "${UPDATED}" 2>/dev/null || true
                fi
            fi
        fi
        echo "Installed and pre-enabled ${UUID} (GNOME Shell Wayland discovers new extensions on next login)."
    fi
fi
