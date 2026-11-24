#!/usr/bin/env bash
# Stop omarchy-dtp-inertial and remove everything install.sh put in place.
# Scrolling goes back to stock as soon as the daemon stops.
#
#   ./uninstall.sh                 remove everything
#   ./uninstall.sh --keep-config   keep /etc/omarchy-dtp-inertial

set -euo pipefail

PREFIX=/usr/local
CONF_DIR=/etc/omarchy-dtp-inertial
SERVICE=omarchy-dtp-inertial.service
keep_config=false

case ${1:-} in
  "") ;;
  --keep-config) keep_config=true ;;
  -h | --help)
    echo "Usage: uninstall.sh [--keep-config]"
    exit 0
    ;;
  *)
    echo "uninstall: unknown argument: $1" >&2
    exit 1
    ;;
esac

echo "Removing (sudo)..."
sudo systemctl disable --now "$SERVICE" 2>/dev/null || true
sudo rm -f "/etc/systemd/system/$SERVICE" "$PREFIX/bin/omarchy-dtp-inertiad" "$PREFIX/bin/omarchy-dtp-inertial"
sudo rm -rf "$PREFIX/share/omarchy-dtp-inertial"
sudo rm -f /etc/udev/rules.d/90-omarchy-dtp-inertial.rules
sudo udevadm control --reload
$keep_config || sudo rm -rf "$CONF_DIR"
sudo systemctl daemon-reload
echo "Removed."
