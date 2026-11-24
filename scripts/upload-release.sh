#!/usr/bin/env bash
# Uploads Nexa Assistant release installers (.exe for Windows, .deb for Linux,
# .apk for Android) to assistant.nexadownloadmanager.com and verifies the live
# public endpoints afterward.
#
#   scripts/upload-release.sh [--windows dist/nexa-assistant-1.0.0-win64-setup.exe] \
#                             [--linux dist/ci/nexa-assistant_1.0.0_amd64.deb] \
#                             [--android dist/nexa-phone-1.0.0-arm64.apk] \
#                             [--version 1.0.0] [--changelog "..."] [--api] [--ssh]
#
# Transport modes:
#   - Auto (default): tests Hostinger SSH (u941499432@147.93.92.80:65002). If SSH shell
#     access is enabled, uploads via legacy `scp -O`, verifies SHA-256 on the server, and
#     atomically updates the MariaDB `releases` row (`product='assistant'`). If SSH returns
#     `/sbin/nologin` (Hostinger hPanel SSH disabled), falls back to the HTTPS Admin API.
#   - HTTPS Admin API (--api or fallback): uses NEXA_ADMIN_TOKEN, or logs in via
#     POST /api/admin/login with NEXA_ADMIN_EMAIL + NEXA_ADMIN_PASSWORD (+ NEXA_ADMIN_TOTP
#     if 2FA is enabled), then streams PUT /api/admin/releases/<id>/artifact/<os>.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
WIN_FILE=""
LINUX_FILE=""
ANDROID_FILE=""
VERSION=""
CHANGELOG=""
FORCE_MODE=""

while [[ $# -gt 0 ]]; do
    case "$1" in
        --windows) WIN_FILE="$2"; shift 2 ;;
        --linux) LINUX_FILE="$2"; shift 2 ;;
        --android) ANDROID_FILE="$2"; shift 2 ;;
        --version) VERSION="$2"; shift 2 ;;
        --changelog) CHANGELOG="$2"; shift 2 ;;
        --api) FORCE_MODE="api"; shift ;;
        --ssh) FORCE_MODE="ssh"; shift ;;
        -h|--help)
            sed -n '2,18p' "${BASH_SOURCE[0]}"
            exit 0
            ;;
        *) echo "Unknown option: $1" >&2; exit 2 ;;
    esac
done

if [[ -z "$WIN_FILE" && -z "$LINUX_FILE" && -z "$ANDROID_FILE" ]]; then
    echo "Usage: scripts/upload-release.sh [--windows <setup.exe>] [--linux <pkg.deb>] [--android <phone.apk>] [--version <ver>]" >&2
    exit 2
fi

if [[ -z "$VERSION" ]]; then
    VERSION="$(sed -n 's/^\s*VERSION \([0-9][0-9.]*\).*/\1/p' "$ROOT/CMakeLists.txt" | head -1)"
fi
[[ -n "$VERSION" ]] || { echo "Could not determine version; pass --version" >&2; exit 1; }

# The Linux freeze (scripts/linux_freeze.py): Linux shipped as 1.0.2 and later releases are for Windows only.
if [[ -n "$LINUX_FILE" && "${NEXA_LINUX_UNFREEZE:-}" != "1" ]]; then
    echo "Linux is frozen at 1.0.2: --linux needs the owner's go (NEXA_LINUX_UNFREEZE=1)." >&2
    exit 1
fi
# The server serves ONE latest release row for every OS: a new version without an OS's file makes that OS's download
# 404, and copying the old file into the new row would offer Linux users the same package as an update, forever. Until
# the server picks each OS's newest file on its own, a new version must carry every OS the live release has.
if [[ "${NEXA_ALLOW_PARTIAL_RELEASE:-}" != "1" ]]; then
    live_json="$(curl -fsS "${PUBLIC_BASE:-https://assistant.nexadownloadmanager.com}/api/releases/latest?product=assistant" || true)"
    missing="$(LIVE_JSON="$live_json" NEW_VERSION="$VERSION" HAVE_WIN="${WIN_FILE:+1}" HAVE_LINUX="${LINUX_FILE:+1}" \
        HAVE_ANDROID="${ANDROID_FILE:+1}" python3 -I -c '
import json, os
try:
    live = json.loads(os.environ["LIVE_JSON"]).get("data") or {}
except ValueError:
    live = {}
if live.get("version") and live["version"] != os.environ["NEW_VERSION"]:
    for os_name, flag, have in (("windows", "hasWindowsFile", "HAVE_WIN"), ("linux", "hasLinuxFile", "HAVE_LINUX"),
                                ("android", "hasAndroidFile", "HAVE_ANDROID")):
        if live.get(flag) and not os.environ.get(have):
            print(os_name)
')"
    if [[ -n "$missing" ]]; then
        echo "Refusing: version $VERSION would replace the live release without its $(echo $missing | tr ' ' ',') file(s)," >&2
        echo "and the server serves only the latest release, so those downloads would 404. Make the server serve each" >&2
        echo "OS's newest file first (NDM backend), or set NEXA_ALLOW_PARTIAL_RELEASE=1 with the owner's go." >&2
        exit 1
    fi
fi

SSH_USER="${SSH_USER:-u941499432}"
SSH_HOST="${SSH_HOST:-147.93.92.80}"
SSH_PORT="${SSH_PORT:-65002}"
REMOTE_BASE="${REMOTE_BASE:-/home/${SSH_USER}/domains/nexadownloadmanager.com}"
PUBLIC_BASE="${PUBLIC_BASE:-https://assistant.nexadownloadmanager.com}"
ADMIN_API_BASE="${ADMIN_API_BASE:-https://nexadownloadmanager.com/api}"

die() { echo "ERROR: $*" >&2; exit 1; }

norm_ver() {
    python3 - "$1" <<'PY'
import sys
v = sys.argv[1].split("-", 1)[0]
parts = [str(int(p)) if p.isdigit() else "0" for p in v.split(".")]
while len(parts) > 1 and parts[-1] == "0":
    parts.pop()
print(".".join(parts))
PY
}

verify_local_artifact() {
    local os="$1" file="$2"
    [[ -f "$file" && -s "$file" ]] || die "Missing or empty $os artifact: $file"
    local sha size ext
    sha="$(sha256sum "$file" | awk '{print $1}')"
    size="$(stat -c%s "$file")"
    ext="${file##*.}"
    ext=".${ext,,}"

    if [[ "$os" == "windows" ]]; then
        [[ "$ext" == ".exe" || "$ext" == ".msi" || "$ext" == ".zip" ]] || die "Unexpected Windows artifact extension: $file"
        local pe_ver
        pe_ver="$(python3 - "$file" <<'PY'
import struct, sys
path = sys.argv[1]
sig = struct.pack("<I", 0xfeef04bd)
tail = 24
carry = b""
with open(path, "rb") as f:
    header = f.read(2)
    if header != b"MZ":
        print("ERR:not_pe")
        sys.exit(0)
    f.seek(0)
    while True:
        chunk = f.read(1024 * 1024)
        if not chunk:
            break
        win = carry + chunk
        idx = win.find(sig)
        if idx >= 0 and idx + tail <= len(win):
            pms, pls = struct.unpack_from("<II", win, idx + 16)
            parts = [(pms >> 16) & 0xffff, pms & 0xffff, (pls >> 16) & 0xffff, pls & 0xffff]
            while len(parts) > 3 and parts[-1] == 0:
                parts.pop()
            print(".".join(str(x) for x in parts))
            sys.exit(0)
        carry = win[-(len(sig) - 1 + tail):]
print("ERR:no_version_resource")
PY
)"
        if [[ "$pe_ver" == ERR:* ]]; then
            die "PE version check failed for $file ($pe_ver)"
        fi
        if [[ "$(norm_ver "$pe_ver")" != "$(norm_ver "$VERSION")" ]]; then
            die "Windows installer PE version ($pe_ver) does not match --version ($VERSION)"
        fi
        echo "== Verified Windows PE version: $pe_ver ($size bytes, sha256=$sha)"
    elif [[ "$os" == "linux" ]]; then
        [[ "$ext" == ".deb" ]] || die "Unexpected Linux artifact extension: $file"
        local deb_pkg deb_ver
        deb_pkg="$(dpkg-deb -f "$file" Package)"
        deb_ver="$(dpkg-deb -f "$file" Version)"
        [[ "$deb_pkg" == "nexa-assistant" ]] || die "Expected Debian Package 'nexa-assistant', got '$deb_pkg'"
        if [[ "$(norm_ver "$deb_ver")" != "$(norm_ver "$VERSION")" ]]; then
            die "Linux .deb version ($deb_ver) does not match --version ($VERSION)"
        fi
        echo "== Verified Linux .deb package: $deb_pkg $deb_ver ($size bytes, sha256=$sha)"
    elif [[ "$os" == "android" ]]; then
        [[ "$ext" == ".apk" ]] || die "Unexpected Android artifact extension: $file"
        local contents aapt2 badging apk_pkg apk_ver
        contents="$(unzip -Z1 "$file")" || die "Could not inspect APK archive: $file"
        for req in "AndroidManifest.xml" "lib/arm64-v8a/libnexa-phone_arm64-v8a.so" "lib/arm64-v8a/libcrypto_3.so" "lib/arm64-v8a/libssl_3.so"; do
            grep -qx "$req" <<< "$contents" || die "Android APK missing required entry '$req': $file"
        done
        aapt2="$(ls -d "${HOME}/Android/Sdk/build-tools"/*/aapt2 2>/dev/null | sort -V | tail -n 1 || true)"
        if [[ -n "$aapt2" && -x "$aapt2" ]]; then
            badging="$("$aapt2" dump badging "$file")"
            badging="${badging%%$'\n'*}"
            apk_pkg="$(sed -n "s/.* name='\([^']*\)'.*/\1/p" <<< "$badging")"
            apk_ver="$(sed -n "s/.* versionName='\([^']*\)'.*/\1/p" <<< "$badging")"
            [[ "$apk_pkg" == "org.nexa.phone" ]] || die "Expected Android package 'org.nexa.phone', got '$apk_pkg'"
            if [[ "$(norm_ver "$apk_ver")" != "$(norm_ver "$VERSION")" ]]; then
                die "Android APK versionName ($apk_ver) does not match --version ($VERSION)"
            fi
            echo "== Verified Android APK: $apk_pkg $apk_ver ($size bytes, sha256=$sha)"
        else
            echo "== Verified Android APK entries ($size bytes, sha256=$sha)"
        fi
    fi
}

upload_via_ssh() {
    local os="$1" file="$2"
    local sha size base ext uuid dir_script upload_dir incoming final_name final
    sha="$(sha256sum "$file" | awk '{print $1}')"
    size="$(stat -c%s "$file")"
    base="$(basename "$file")"
    ext=".${base##*.}"
    ext="${ext,,}"
    uuid="$(python3 -c 'import uuid; print(uuid.uuid4())')"

    dir_script="$(python3 - "$REMOTE_BASE" <<'PY'
import base64, json, sys
base = sys.argv[1]
code = f"""
import os
base = {json.dumps(base)}
env_path = os.path.join(base, 'nexa-api', '.env')
upload_dir = ''
if os.path.isfile(env_path):
    with open(env_path, 'r', encoding='utf-8') as f:
        for line in f:
            s = line.strip()
            if not s or s.startswith('#') or '=' not in s:
                continue
            k, v = s.split('=', 1)
            if k.strip() != 'RELEASE_UPLOAD_DIR':
                continue
            v = v.strip()
            if len(v) >= 2 and v[0] == v[-1] and v[0] in ('"', "'"):
                v = v[1:-1]
            upload_dir = v.strip()
            break
if not upload_dir:
    upload_dir = os.path.join(base, 'nexa-api', 'uploads', 'releases')
elif not os.path.isabs(upload_dir):
    upload_dir = os.path.normpath(os.path.join(base, 'nexa-api', upload_dir))
os.makedirs(upload_dir, exist_ok=True)
print(upload_dir)
"""
print(base64.b64encode(code.encode()).decode())
PY
)"
    upload_dir="$(ssh -p "$SSH_PORT" -o BatchMode=yes -o ConnectTimeout=25 "${SSH_USER}@${SSH_HOST}" \
        "exec python3 -c \"import base64; exec(base64.b64decode('${dir_script}').decode())\"" | tr -d '\r\n')"
    [[ -n "$upload_dir" && "$upload_dir" == /* ]] || die "Failed to resolve remote RELEASE_UPLOAD_DIR: '${upload_dir}'"

    incoming="${upload_dir}/.incoming-${os}-${VERSION}-${uuid}${ext}"
    final_name="${os}-${VERSION}-${uuid}${ext}"
    final="${upload_dir}/${final_name}"

    echo "== Uploading $base ($size bytes) to Hostinger (${upload_dir}) via scp -O..."
    scp -O -P "$SSH_PORT" -o ConnectTimeout=25 -o ServerAliveInterval=15 \
        "$file" "${SSH_USER}@${SSH_HOST}:${incoming}"

    echo "== Verifying remote SHA-256 and promoting $final_name..."
    local remote_sha
    remote_sha="$(ssh -p "$SSH_PORT" -o BatchMode=yes -o ConnectTimeout=25 "${SSH_USER}@${SSH_HOST}" \
        "exec sha256sum '${incoming}'" | awk '{print $1}')"
    [[ "$remote_sha" == "$sha" ]] || die "Remote SHA-256 mismatch: expected $sha, got $remote_sha"

    ssh -p "$SSH_PORT" -o BatchMode=yes -o ConnectTimeout=25 "${SSH_USER}@${SSH_HOST}" \
        "exec chmod 644 '${incoming}'"
    ssh -p "$SSH_PORT" -o BatchMode=yes -o ConnectTimeout=25 "${SSH_USER}@${SSH_HOST}" \
        "exec mv '${incoming}' '${final}'"

    echo "== Updating MariaDB releases row (product=assistant, version=${VERSION})..."
    local db_script
    db_script="$(python3 - "$REMOTE_BASE" "$os" "$VERSION" "$final_name" "$base" "$size" "$sha" "$CHANGELOG" "$upload_dir" <<'PY'
import base64, json, sys
payload = {
    "remote_base": sys.argv[1],
    "os": sys.argv[2],
    "version": sys.argv[3],
    "stored": sys.argv[4],
    "filename": sys.argv[5],
    "size": int(sys.argv[6]),
    "sha256": sys.argv[7],
    "changelog": sys.argv[8],
    "upload_dir": sys.argv[9],
}
code = f"""
import json, os, shutil, subprocess, sys
cfg = {json.dumps(payload)}
env = {{}}
with open(cfg['remote_base'] + '/nexa-api/.env', 'r', encoding='utf-8') as f:
    for line in f:
        s = line.strip()
        if not s or s.startswith('#') or '=' not in s:
            continue
        k, v = s.split('=', 1)
        v = v.strip()
        if len(v) >= 2 and v[0] == v[-1] and v[0] in ('"', "'"):
            v = v[1:-1]
        env[k.strip()] = v

def sql_str(s):
    return "'" + s.replace('\\\\', '\\\\\\\\').replace("'", "\\\\'") + "'"

def run_sql(q):
    cli = shutil.which('mariadb') or shutil.which('mysql')
    if not cli:
        raise RuntimeError('Neither mariadb nor mysql client found on remote host')
    e = os.environ.copy()
    e['MYSQL_PWD'] = env['MYSQL_PASS']
    cmd = [cli, '-N', '-B', '-h', env.get('MYSQL_HOST', '127.0.0.1'),
           '-P', env.get('MYSQL_PORT', '3306'), '-u', env['MYSQL_USER'], env['MYSQL_DB'], '-e', q]
    return subprocess.check_output(cmd, env=e, universal_newlines=True)

row = run_sql("SELECT id, COALESCE(windows_file,''), COALESCE(linux_file,''), COALESCE(android_file,''), COALESCE(changelog,'') FROM releases WHERE product='assistant' AND version=" + sql_str(cfg['version'])).strip()
old_file = ''
existing_changelog = ''
if row:
    parts = row.split('\\t')
    idx_map = {{'windows': 1, 'linux': 2, 'android': 3}}
    idx = idx_map.get(cfg['os'], 1)
    old_file = parts[idx] if len(parts) > idx else ''
    existing_changelog = parts[4] if len(parts) > 4 else ''

changelog = cfg['changelog']
if not changelog:
    if existing_changelog and 'Linux (Ubuntu 24.04 / Debian 13)' in existing_changelog and cfg['os'] == 'windows' and 'Windows' not in existing_changelog:
        changelog = existing_changelog.replace('for Linux (Ubuntu 24.04 / Debian 13)', 'for Linux (Ubuntu 24.04 / Debian 13) and Windows (x64)')
    elif existing_changelog:
        changelog = existing_changelog
    else:
        changelog = 'Nexa Assistant v' + cfg['version']

col = cfg['os']
if col not in ('windows', 'linux', 'android'):
    raise RuntimeError('Unsupported OS: ' + str(col))
sql = (
    "START TRANSACTION; "
    "UPDATE releases SET is_latest=0 WHERE product='assistant' AND is_latest=1 AND version<>" + sql_str(cfg['version']) + "; "
    f"INSERT INTO releases (product, version, windows_url, linux_url, android_url, {{col}}_sha256, {{col}}_file, {{col}}_filename, {{col}}_size, changelog, is_latest) "
    f"VALUES ('assistant', {{sql_str(cfg['version'])}}, '', '', '', {{sql_str(cfg['sha256'])}}, {{sql_str(cfg['stored'])}}, {{sql_str(cfg['filename'])}}, {{cfg['size']}}, {{sql_str(changelog)}}, 1) "
    f"ON DUPLICATE KEY UPDATE {{col}}_sha256=VALUES({{col}}_sha256), {{col}}_file=VALUES({{col}}_file), {{col}}_filename=VALUES({{col}}_filename), {{col}}_size=VALUES({{col}}_size), changelog=VALUES(changelog), is_latest=1; "
    "COMMIT; "
    "SELECT id, product, version, is_latest, COALESCE(windows_file,''), COALESCE(windows_sha256,''), COALESCE(linux_file,''), COALESCE(linux_sha256,''), COALESCE(android_file,''), COALESCE(android_sha256,'') FROM releases WHERE product='assistant' ORDER BY id;"
)
print(run_sql(sql), end='')
if old_file and old_file != cfg['stored']:
    old_path = os.path.join(cfg['upload_dir'], os.path.basename(old_file))
    if os.path.isfile(old_path):
        os.remove(old_path)
"""
print(base64.b64encode(code.encode()).decode())
PY
)"
    ssh -p "$SSH_PORT" -o BatchMode=yes -o ConnectTimeout=25 "${SSH_USER}@${SSH_HOST}" \
        "exec python3 -c \"import base64; exec(base64.b64decode('${db_script}').decode())\""
}

obtain_admin_token() {
    if [[ -n "${NEXA_ADMIN_TOKEN:-}" ]]; then
        printf '%s' "$NEXA_ADMIN_TOKEN"
        return 0
    fi
    if [[ -z "${NEXA_ADMIN_EMAIL:-}" || -z "${NEXA_ADMIN_PASSWORD:-}" ]]; then
        die "Hostinger SSH is disabled (/sbin/nologin) and neither NEXA_ADMIN_TOKEN nor NEXA_ADMIN_EMAIL/NEXA_ADMIN_PASSWORD is set. Enable SSH in Hostinger hPanel -> Advanced -> SSH Access, or export admin credentials and re-run."
    fi
    local login_resp token requires_2fa challenge
    login_resp="$(curl -fsSL -X POST "${ADMIN_API_BASE}/admin/login" \
        -H "Content-Type: application/json" \
        -d "$(python3 -c 'import json,os; print(json.dumps({"email":os.environ["NEXA_ADMIN_EMAIL"],"password":os.environ["NEXA_ADMIN_PASSWORD"]}))')")"
    requires_2fa="$(python3 -c 'import json,sys; d=json.loads(sys.argv[1]).get("data",{}); print("1" if d.get("requiresTwoFactor") else "0")' "$login_resp")"
    if [[ "$requires_2fa" == "1" ]]; then
        [[ -n "${NEXA_ADMIN_TOTP:-}" ]] || die "Admin account requires 2FA; export NEXA_ADMIN_TOTP and re-run"
        challenge="$(python3 -c 'import json,sys; print(json.loads(sys.argv[1])["data"]["challenge"])' "$login_resp")"
        login_resp="$(curl -fsSL -X POST "${ADMIN_API_BASE}/admin/login/2fa" \
            -H "Content-Type: application/json" \
            -d "$(python3 -c 'import json,os,sys; print(json.dumps({"challenge":sys.argv[1],"code":os.environ["NEXA_ADMIN_TOTP"]}))' "$challenge")")"
    fi
    token="$(python3 -c 'import json,sys; print(json.loads(sys.argv[1])["data"]["token"])' "$login_resp")"
    [[ -n "$token" ]] || die "Failed to obtain admin bearer token"
    printf '%s' "$token"
}

upload_via_api() {
    local os="$1" file="$2" token="$3"
    local base releases_json release_id existing_changelog
    base="$(basename "$file")"
    releases_json="$(curl -fsSL -H "Authorization: Bearer ${token}" "${ADMIN_API_BASE}/admin/releases?product=assistant")"
    release_id="$(python3 -c 'import json,sys
rows=json.loads(sys.argv[1]).get("data",[])
for r in rows:
    if r.get("version")==sys.argv[2]:
        print(r["id"])
        break
' "$releases_json" "$VERSION")"
    if [[ -z "$release_id" ]]; then
        local create_body create_resp
        create_body="$(python3 -c 'import json,sys; print(json.dumps({"product":"assistant","version":sys.argv[1],"changelog":sys.argv[2] or f"Nexa Assistant v{sys.argv[1]}","isLatest":True}))' "$VERSION" "$CHANGELOG")"
        create_resp="$(curl -fsSL -X POST -H "Authorization: Bearer ${token}" -H "Content-Type: application/json" -d "$create_body" "${ADMIN_API_BASE}/admin/releases")"
        release_id="$(python3 -c 'import json,sys; print(json.loads(sys.argv[1])["data"]["id"])' "$create_resp")"
    fi
    echo "== Uploading $base to ${ADMIN_API_BASE}/admin/releases/${release_id}/artifact/${os}..."
    curl -fSL -X PUT \
        -H "Authorization: Bearer ${token}" \
        -H "Content-Type: application/octet-stream" \
        -H "X-Filename: ${base}" \
        --data-binary @"$file" \
        "${ADMIN_API_BASE}/admin/releases/${release_id}/artifact/${os}" >/dev/null

    if [[ -n "$CHANGELOG" ]]; then
        local upd_body
        upd_body="$(python3 -c 'import json,sys; print(json.dumps({"changelog":sys.argv[1]}))' "$CHANGELOG")"
        curl -fsSL -X PUT -H "Authorization: Bearer ${token}" -H "Content-Type: application/json" -d "$upd_body" \
            "${ADMIN_API_BASE}/admin/releases/${release_id}" >/dev/null
    fi
}

verify_live_endpoint() {
    local os="$1" expected_sha="$2"
    echo "== Verifying live ${PUBLIC_BASE} endpoints for $os..."
    local latest_json
    latest_json="$(curl -fsSL "${PUBLIC_BASE}/api/releases/latest?product=assistant")"
    python3 - "$latest_json" "$os" "$VERSION" "$expected_sha" <<'PY'
import json, sys
data = json.loads(sys.argv[1])["data"]
os_name, ver, sha = sys.argv[2], sys.argv[3], sys.argv[4]
assert data["product"] == "assistant", f"unexpected product: {data['product']}"
assert data["version"] == ver, f"expected version {ver}, got {data['version']}"
if os_name == "windows":
    assert data["hasWindowsFile"] is True, "hasWindowsFile is not true"
    assert data["windowsSha256"] == sha, f"windowsSha256 mismatch: {data['windowsSha256']} != {sha}"
elif os_name == "linux":
    assert data["hasLinuxFile"] is True, "hasLinuxFile is not true"
    assert data["linuxSha256"] == sha, f"linuxSha256 mismatch: {data['linuxSha256']} != {sha}"
elif os_name == "android":
    assert data["hasAndroidFile"] is True, "hasAndroidFile is not true"
    assert data["androidSha256"] == sha, f"androidSha256 mismatch: {data['androidSha256']} != {sha}"
else:
    raise AssertionError(f"unsupported os: {os_name}")
print(f"   latest API OK: v{data['version']} {os_name} sha256={sha}")
PY
    local headers http_code
    headers="$(curl -sSI "${PUBLIC_BASE}/api/releases/download/${os}?product=assistant")"
    http_code="$(printf '%s\n' "$headers" | awk 'toupper($1) ~ /^HTTP\// {code=$2} END {print code}')"
    [[ "$http_code" == "200" ]] || die "Expected HTTP 200 on download/${os}, got ${http_code}"
    printf '%s\n' "$headers" | grep -iq "x-checksum-sha256: ${expected_sha}" \
        || die "Missing or mismatched X-Checksum-Sha256 header on download/${os}"
    if [[ "$os" == "android" ]]; then
        printf '%s\n' "$headers" | grep -iq "content-type: application/vnd.android.package-archive" \
            || die "Missing Android APK Content-Type header on download/android"
    fi
    echo "   download/${os} HEAD OK (200, X-Checksum-Sha256 verified)"

    local feed_json
    feed_json="$(curl -fsSL "${PUBLIC_BASE}/api/releases/feed?product=assistant&os=${os}")"
    python3 - "$feed_json" "$VERSION" "$expected_sha" <<'PY'
import json, sys
feed = json.loads(sys.argv[1])
assert feed["version"] == sys.argv[2], f"feed version mismatch: {feed['version']}"
assert feed["sha256"] == sys.argv[3], f"feed sha256 mismatch: {feed['sha256']}"
assert feed.get("signature"), "feed signature missing"
assert feed.get("url"), "feed url missing"
print(f"   feed API OK: v{feed['version']} signed url={feed['url']}")
PY
}

[[ -n "$WIN_FILE" ]] && verify_local_artifact windows "$WIN_FILE"
[[ -n "$LINUX_FILE" ]] && verify_local_artifact linux "$LINUX_FILE"
[[ -n "$ANDROID_FILE" ]] && verify_local_artifact android "$ANDROID_FILE"

TRANSPORT="$FORCE_MODE"
if [[ -z "$TRANSPORT" ]]; then
    if [[ "$(ssh -p "$SSH_PORT" -o BatchMode=yes -o ConnectTimeout=15 "${SSH_USER}@${SSH_HOST}" "exec echo ok" 2>/dev/null || true)" == "ok" ]]; then
        TRANSPORT="ssh"
    else
        TRANSPORT="api"
    fi
elif [[ "$TRANSPORT" == "ssh" ]]; then
    if [[ "$(ssh -p "$SSH_PORT" -o BatchMode=yes -o ConnectTimeout=15 "${SSH_USER}@${SSH_HOST}" "exec echo ok" 2>/dev/null || true)" != "ok" ]]; then
        die "SSH check to ${SSH_USER}@${SSH_HOST}:${SSH_PORT} failed (if Hostinger returned /sbin/nologin, enable SSH Access in hPanel -> Advanced -> SSH Access)"
    fi
fi

echo "== Using transport: $TRANSPORT"
if [[ "$TRANSPORT" == "ssh" ]]; then
    [[ -n "$WIN_FILE" ]] && upload_via_ssh windows "$WIN_FILE"
    [[ -n "$LINUX_FILE" ]] && upload_via_ssh linux "$LINUX_FILE"
    [[ -n "$ANDROID_FILE" ]] && upload_via_ssh android "$ANDROID_FILE"
else
    ADMIN_TOKEN="$(obtain_admin_token)"
    [[ -n "$WIN_FILE" ]] && upload_via_api windows "$WIN_FILE" "$ADMIN_TOKEN"
    [[ -n "$LINUX_FILE" ]] && upload_via_api linux "$LINUX_FILE" "$ADMIN_TOKEN"
    [[ -n "$ANDROID_FILE" ]] && upload_via_api android "$ANDROID_FILE" "$ADMIN_TOKEN"
fi

if [[ -n "$WIN_FILE" ]]; then
    verify_live_endpoint windows "$(sha256sum "$WIN_FILE" | awk '{print $1}')"
fi
if [[ -n "$LINUX_FILE" ]]; then
    verify_live_endpoint linux "$(sha256sum "$LINUX_FILE" | awk '{print $1}')"
fi
if [[ -n "$ANDROID_FILE" ]]; then
    verify_live_endpoint android "$(sha256sum "$ANDROID_FILE" | awk '{print $1}')"
fi

echo "== Release upload and live verification complete."
