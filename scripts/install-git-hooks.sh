#!/usr/bin/env bash
# Installs this repository's git hooks: a pre-commit hook that refuses a commit changing anything Linux compiles or
# ships (the Linux freeze, scripts/linux_freeze.py — Linux shipped as 1.0.2; later changes are for Windows only).
# Run once per clone: scripts/install-git-hooks.sh
set -euo pipefail

root="$(git -C "$(dirname "$0")" rev-parse --show-toplevel)"
hooks="$(git -C "$root" rev-parse --git-path hooks)"
[[ "$hooks" = /* ]] || hooks="$root/$hooks"
mkdir -p "$hooks"
hook="$hooks/pre-commit"

if [[ -e "$hook" ]] && ! grep -q "linux_freeze.py" "$hook"; then
    echo "A pre-commit hook of another kind is already at $hook: add this line to it by hand:" >&2
    echo "  python3 -I \"\$(git rev-parse --show-toplevel)/scripts/linux_freeze.py\" check --staged || exit 1" >&2
    exit 1
fi

cat > "$hook" <<'EOF'
#!/bin/sh
# The Linux freeze (scripts/install-git-hooks.sh): Linux shipped as 1.0.2; later changes are for Windows only.
exec python3 -I "$(git rev-parse --show-toplevel)/scripts/linux_freeze.py" check --staged
EOF
chmod +x "$hook"
echo "Installed the Linux-freeze pre-commit hook: $hook"
