#!/usr/bin/env bash
# Build and install omarchy-dtp-inertial, then start it. The system parts
# (binaries, systemd service, udev rule, settings file) need sudo. Safe to run again: it
# rebuilds, reinstalls, restarts the daemon and keeps your settings.
#
#   ./install.sh

set -euo pipefail

ROOT="$(cd "$(dirname "$0")" && pwd)"
PREFIX=/usr/local
CONF_DIR=/etc/omarchy-dtp-inertial
CONF="$CONF_DIR/inertial.conf"
SERVICE=omarchy-dtp-inertial.service
RULES=/etc/udev/rules.d/90-omarchy-dtp-inertial.rules

fail() {
  echo "install: $*" >&2
  exit 1
}

if [[ ${1:-} == "-h" || ${1:-} == "--help" ]]; then
  echo "Usage: install.sh"
  echo "Builds the daemon, installs it with a systemd service, and turns touchpad momentum on."
  exit 0
fi
[[ $# -eq 0 ]] || fail "unknown argument: $1"
[[ $EUID -ne 0 ]] || fail "run as your user; it asks for sudo when it needs it"

missing=()
for tool in cc make pkg-config; do
  command -v "$tool" >/dev/null || { missing+=(base-devel); break; }
done
if command -v pkg-config >/dev/null; then
  pkg-config --exists libevdev || missing+=(libevdev)
  pkg-config --exists libinput || missing+=(libinput)
else
  missing+=(libevdev libinput)
fi
if [[ ${#missing[@]} -gt 0 ]]; then
  echo "Installing ${missing[*]} to build the daemon..."
  omarchy-pkg-add "${missing[@]}" || fail "could not install ${missing[*]}: sudo pacman -S --needed ${missing[*]}"
fi

echo "Building..."
make -C "$ROOT" --no-print-directory
"$ROOT/build/test_momentum"

echo "Installing (sudo)..."
sudo install -Dm755 "$ROOT/build/omarchy-dtp-inertiad" "$PREFIX/bin/omarchy-dtp-inertiad"
sudo install -Dm755 "$ROOT/bin/omarchy-dtp-inertial" "$PREFIX/bin/omarchy-dtp-inertial"
sudo install -Dm644 "$ROOT/system/$SERVICE" "/etc/systemd/system/$SERVICE"
sudo install -Dm644 "$ROOT/system/90-omarchy-dtp-inertial.rules" "$RULES"
sudo install -Dm644 "$ROOT/overlay/shell.qml" "$PREFIX/share/omarchy-dtp-inertial/overlay/shell.qml"
sudo install -d -m755 "$CONF_DIR"
if sudo test -f "$CONF"; then
  echo "Keeping your settings in $CONF"
  # glide_ms (a decay time) became glide_min_ms and glide_max_ms (how long a gentle and
  # a hard flick glide). Replace the old line, keeping everything else.
  if sudo grep -q -E '^[[:space:]]*glide_ms[[:space:]]*=' "$CONF"; then
    sudo sed -i -E '/^[[:space:]]*glide_ms[[:space:]]*=/d' "$CONF"
    echo "glide_min_ms = 500" | sudo tee -a "$CONF" >/dev/null
    echo "glide_max_ms = 5000" | sudo tee -a "$CONF" >/dev/null
    echo "Your glide_ms setting is replaced by glide_min_ms and glide_max_ms (see: omarchy-dtp-inertial config)."
  fi
else
  sudo install -m664 -o root -g wheel "$ROOT/config/inertial.conf" "$CONF"
  # First install: take your compositor's scroll settings, so the coasting points
  # the same way and goes the same distance as your fingers.
  "$PREFIX/bin/omarchy-dtp-inertial" sync || echo "Could not read Hyprland's scroll settings; run 'omarchy-dtp-inertial sync' from your desktop."
fi

sudo udevadm control --reload
sudo systemctl daemon-reload
sudo systemctl enable "$SERVICE" >/dev/null 2>&1
sudo systemctl restart "$SERVICE"

sleep 1
if systemctl is-active --quiet "$SERVICE"; then
  echo "Touchpad momentum is running. Turn it off with: omarchy-dtp-inertial off"
  echo "Tune it with: omarchy-dtp-inertial set glide_max_ms 4000   (and: set gain 1.2)"
else
  echo "The daemon did not start. Its log:" >&2
  journalctl -u "$SERVICE" -n 20 -o cat --no-pager >&2 || true
  exit 1
fi

if ! id -nG | tr ' ' '\n' | grep -qx wheel; then
  echo
  echo "Note: you are not in the wheel group, so 'omarchy-dtp-inertial on/off/set'"
  echo "needs sudo. Add yourself with: sudo usermod -aG wheel $USER"
fi
