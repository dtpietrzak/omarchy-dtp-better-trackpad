#!/usr/bin/env bash
# Remove trackpad modules. Each module's trackpad is back to stock as soon as
# its service stops.
#
#   ./uninstall.sh                      choose from the installed ones
#   ./uninstall.sh --all                every installed module
#   ./uninstall.sh inertial             just the ones named
#   ./uninstall.sh --keep-config ...    keep the modules' settings files
#   ./uninstall.sh --dry-run ...        say what would be removed, change nothing

set -euo pipefail

BT_PROGRAM=uninstall
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
# shellcheck source=lib/modules.sh
source "$ROOT/lib/modules.sh"

all=false
dry=false
keep=()
selected=()
for arg in "$@"; do
  case $arg in
    -h | --help)
      echo "Usage: uninstall.sh [--all | MODULE...] [--keep-config] [--dry-run]"
      exit 0
      ;;
    --all) all=true ;;
    --dry-run) dry=true ;;
    --keep-config) keep=(--keep-config) ;;
    -*) bt_fail "unknown option: $arg" ;;
    *) selected+=("$arg") ;;
  esac
done

[[ $EUID -ne 0 ]] || bt_fail "run as your user; it asks for sudo when it needs it"

installed=()
for name in $(bt_modules); do
  bt_installed "$name" && installed+=("$name")
done

if $all; then
  [[ ${#selected[@]} -eq 0 ]] || bt_fail "use --all or module names, not both"
  selected=("${installed[@]}")
  if [[ ${#selected[@]} -eq 0 ]]; then
    echo "Nothing is installed."
    exit 0
  fi
elif [[ ${#selected[@]} -eq 0 ]]; then
  [[ ${#installed[@]} -gt 0 ]] || {
    echo "Nothing is installed."
    exit 0
  }
  [[ -t 0 ]] || bt_fail "nothing chosen: name modules, or use --all"
  mapfile -t selected < <(bt_pick remove "${installed[@]}")
else
  bt_validate "${selected[@]}"
fi

if [[ ${#selected[@]} -eq 0 ]]; then
  echo "Nothing to remove."
  exit 0
fi

for name in "${selected[@]}"; do
  echo
  echo "== $(bt_info "$name" TITLE)"
  if $dry; then
    echo "would run modules/$name/uninstall.sh ${keep[*]:-}"
    continue
  fi
  "$BT_MODULES_DIR/$name/uninstall.sh" "${keep[@]}" || bt_fail "$name failed to uninstall"
  bt_unregister "$name"
done
echo
if $dry; then
  echo "Nothing was changed."
else
  bt_cleanup_command
  echo "Removed."
fi
