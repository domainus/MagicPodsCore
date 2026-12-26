#!/usr/bin/env bash
# One-line installer for patched MagicPodsCore (head tracking + Apple TiPi auto-switch)
# Supports SteamOS / Steam Deck (MagicPodsDecky) and Desktop Linux / Bazzite (Steam MagicPods).
#
# Usage:
#   curl -fsSL https://raw.githubusercontent.com/domainus/MagicPodsCore/feat/auto-switch/install.sh | bash
#   curl -fsSL https://raw.githubusercontent.com/domainus/MagicPodsCore/feat/auto-switch/install.sh | bash -s -- --skip-bluetooth
#   curl -fsSL https://raw.githubusercontent.com/domainus/MagicPodsCore/feat/auto-switch/install.sh | bash -s -- --uninstall

set -euo pipefail

REPO="domainus/MagicPodsCore"
UA="OpenAI File Downloader, XaiImageApiFetch/1.0"
VERSION="latest"
SKIP_BLUETOOTH=false
UNINSTALL=false

usage() {
  cat <<EOF
Usage: $0 [options]

Options:
  --version <tag>    Install a specific GitHub Release tag (default: latest)
  --skip-bluetooth   Skip adding Apple VendorID (004C) to /etc/bluetooth/main.conf
  --uninstall        Restore original magicpodscore binaries from .orig backups
  -h, --help         Show this help
EOF
}

while [[ $# -gt 0 ]]; do
  case "$1" in
    --version)
      VERSION="${2:?--version requires a tag}"
      shift 2
      ;;
    --skip-bluetooth)
      SKIP_BLUETOOTH=true
      shift
      ;;
    --uninstall)
      UNINSTALL=true
      shift
      ;;
    -h|--help)
      usage
      exit 0
      ;;
    *)
      echo "Unknown option: $1" >&2
      usage >&2
      exit 1
      ;;
  esac
done

DECKY_BIN="$HOME/homebrew/plugins/MagicPodsDecky/bin/magicpodscore"
STEAM_BIN="$HOME/.local/share/Steam/steamapps/common/MagicPods/bin/modules/magicpodscore"
FLATPAK_STEAM_BIN="$HOME/.var/app/com.valvesoftware.Steam/.local/share/Steam/steamapps/common/MagicPods/bin/modules/magicpodscore"
CONFIG_TOML="$HOME/.config/magicpods/config.toml"

TARGETS=()
[[ -e "$DECKY_BIN" ]] && TARGETS+=("decky:$DECKY_BIN")
[[ -e "$STEAM_BIN" ]] && TARGETS+=("steam:$STEAM_BIN")
[[ -e "$FLATPAK_STEAM_BIN" ]] && TARGETS+=("flatpak_steam:$FLATPAK_STEAM_BIN")

if [[ ${#TARGETS[@]} -eq 0 ]]; then
  echo "No existing MagicPods installation found." >&2
  echo "Install MagicPods first via Decky Store (MagicPodsDecky) or Steam (MagicPods), then re-run this script." >&2
  exit 1
fi

restart_target() {
  local kind="$1"
  local action="$2"
  case "$kind" in
    decky)
      if systemctl list-unit-files plugin_loader.service >/dev/null 2>&1; then
        sudo systemctl "$action" plugin_loader.service
      fi
      ;;
    steam|flatpak_steam)
      if systemctl --user list-unit-files app-app.magicpods@autostart.service >/dev/null 2>&1; then
        systemctl --user "$action" app-app.magicpods@autostart.service || true
      elif [[ "$action" == "stop" ]]; then
        pkill -x magicpodscore || true
      fi
      ;;
  esac
}

if [[ "$UNINSTALL" == true ]]; then
  for entry in "${TARGETS[@]}"; do
    kind="${entry%%:*}"
    bin_path="${entry#*:}"
    orig_path="${bin_path}.orig"
    if [[ ! -f "$orig_path" ]]; then
      echo "No backup found at $orig_path; skipping $kind."
      continue
    fi
    echo "Restoring original $kind binary: $bin_path"
    restart_target "$kind" stop
    if [[ "$kind" == "decky" && ! -w "$bin_path" ]]; then
      sudo cp "$orig_path" "$bin_path"
      sudo chmod +x "$bin_path"
    else
      cp "$orig_path" "$bin_path"
      chmod +x "$bin_path"
    fi
    restart_target "$kind" start
    echo "Restored $kind."
  done
  if [[ -f /etc/bluetooth/main.conf.bak-pre-deviceid ]]; then
    echo "Note: /etc/bluetooth/main.conf.bak-pre-deviceid is still present if you also want to revert Apple VendorID."
  fi
  exit 0
fi

TMPDIR=$(mktemp -d)
cleanup() {
  if [[ -d "$TMPDIR" ]]; then
    rm -r -- "$TMPDIR"
  fi
}
trap cleanup EXIT

if [[ "$VERSION" == "latest" ]]; then
  BASE_URL="https://github.com/${REPO}/releases/latest/download"
else
  BASE_URL="https://github.com/${REPO}/releases/download/${VERSION}"
fi

echo "Downloading patched magicpodscore (${VERSION}) from ${REPO}..."
curl -fL -A "$UA" -o "$TMPDIR/magicpodscore" "${BASE_URL}/magicpodscore"
curl -fL -A "$UA" -o "$TMPDIR/magicpodscore.sha256" "${BASE_URL}/magicpodscore.sha256"

EXPECTED_SHA=$(awk '{print $1}' "$TMPDIR/magicpodscore.sha256")
ACTUAL_SHA=$(sha256sum "$TMPDIR/magicpodscore" | awk '{print $1}')
if [[ -z "$EXPECTED_SHA" || "$EXPECTED_SHA" != "$ACTUAL_SHA" ]]; then
  echo "SHA-256 verification failed! expected=$EXPECTED_SHA actual=$ACTUAL_SHA" >&2
  exit 1
fi
echo "SHA-256 verified: $ACTUAL_SHA"
chmod +x "$TMPDIR/magicpodscore"

for entry in "${TARGETS[@]}"; do
  kind="${entry%%:*}"
  bin_path="${entry#*:}"
  orig_path="${bin_path}.orig"
  echo "Installing into $kind: $bin_path"
  restart_target "$kind" stop

  if [[ "$kind" == "decky" && ! -w "$(dirname "$bin_path")" ]]; then
    if [[ ! -f "$orig_path" ]]; then
      sudo cp "$bin_path" "$orig_path"
    fi
    sudo cp "$TMPDIR/magicpodscore" "$bin_path"
    sudo chown "$(id -u):$(id -g)" "$bin_path" || true
    sudo chmod +x "$bin_path"
  else
    if [[ ! -f "$orig_path" ]]; then
      cp "$bin_path" "$orig_path"
    fi
    cp "$TMPDIR/magicpodscore" "$bin_path"
    chmod +x "$bin_path"
  fi

  restart_target "$kind" start
  echo "Installed and restarted $kind."
done

# Enable auto_switch for existing paired AirPods sections in ~/.config/magicpods/config.toml
if [[ -f "$CONFIG_TOML" ]] && command -v python3 >/dev/null 2>&1; then
  python3 - "$CONFIG_TOML" <<'PY'
import re, sys

path = sys.argv[1]
with open(path, "r", encoding="utf-8") as f:
    lines = f.readlines()

mac_re = re.compile(r"^\[([0-9A-Fa-f]{2}(?:_[0-9A-Fa-f]{2}){5})\]\s*$")
defaults = {
    "auto_switch": "true",
    "auto_switch_require_in_ear": "false",
    "auto_switch_pause_on_takeover": "true",
    "auto_switch_release_on_idle": "0",
}

out = []
i = 0
updated_sections = 0
while i < len(lines):
    line = lines[i]
    m = mac_re.match(line)
    if not m:
        out.append(line)
        i += 1
        continue

    out.append(line)
    i += 1
    sec_lines = []
    while i < len(lines) and not lines[i].lstrip().startswith("["):
        sec_lines.append(lines[i])
        i += 1

    seen = set()
    new_sec = []
    for sl in sec_lines:
        key_m = re.match(r"^\s*([A-Za-z0-9_]+)\s*=", sl)
        if key_m and key_m.group(1) in defaults:
            k = key_m.group(1)
            seen.add(k)
            if k == "auto_switch":
                new_sec.append(f"{k} = true\n")
            else:
                new_sec.append(sl)
        else:
            new_sec.append(sl)

    insert_at = len(new_sec)
    while insert_at > 0 and new_sec[insert_at - 1].strip() == "":
        insert_at -= 1
    additions = [f"{k} = {v}\n" for k, v in defaults.items() if k not in seen]
    if additions:
        new_sec[insert_at:insert_at] = additions
    out.extend(new_sec)
    updated_sections += 1

if updated_sections > 0:
    with open(path, "w", encoding="utf-8") as f:
        f.writelines(out)
    print(f"Enabled auto_switch in {path} ({updated_sections} device section(s)).")
PY
fi

# Configure Apple VendorID (004C) in /etc/bluetooth/main.conf for 2-device Apple multipoint
NEED_REPAIR=false
if [[ "$SKIP_BLUETOOTH" == false && -f /etc/bluetooth/main.conf ]]; then
  if grep -Eq '^[[:space:]]*DeviceID[[:space:]]*=[[:space:]]*bluetooth:004C:' /etc/bluetooth/main.conf; then
    echo "Apple VendorID (004C) is already configured in /etc/bluetooth/main.conf."
  else
    echo "Configuring Apple VendorID (004C) in /etc/bluetooth/main.conf for seamless 2-device multipoint..."
    if [[ ! -f /etc/bluetooth/main.conf.bak-pre-deviceid ]]; then
      sudo cp /etc/bluetooth/main.conf /etc/bluetooth/main.conf.bak-pre-deviceid
    fi
    sudo python3 - /etc/bluetooth/main.conf <<'PY'
import re, sys

path = sys.argv[1]
with open(path, "r", encoding="utf-8") as f:
    lines = f.readlines()

target = "DeviceID = bluetooth:004C:0000:0000\n"
out = []
in_general = False
replaced = False
has_general = False

for line in lines:
    stripped = line.strip()
    if stripped.startswith("[") and stripped.endswith("]"):
        if in_general and not replaced:
            out.append(target)
            replaced = True
        in_general = (stripped == "[General]")
        if in_general:
            has_general = True
        out.append(line)
        continue
    if in_general and re.match(r"^[#;[:space:]]*DeviceID\s*=", line):
        if not replaced:
            out.append(target)
            replaced = True
        continue
    out.append(line)

if in_general and not replaced:
    out.append(target)
    replaced = True
if not has_general:
    out.insert(0, "[General]\n" + target + "\n")

with open(path, "w", encoding="utf-8") as f:
    f.writelines(out)
PY
    sudo systemctl restart bluetooth.service
    sleep 1
    bluetoothctl power on >/dev/null 2>&1 || true
    NEED_REPAIR=true
  fi
fi

echo ""
echo "Done! Patched MagicPodsCore is installed and running."
if [[ "$NEED_REPAIR" == true ]]; then
  echo ""
  echo "IMPORTANT (one-time step): Forget and re-pair your AirPods in Bluetooth settings"
  echo "so your AirPods cache the Apple VendorID (004C) and enable 2-device multipoint."
fi
