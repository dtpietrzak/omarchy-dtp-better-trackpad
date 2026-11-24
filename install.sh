#!/usr/bin/env bash
# Install the trackpad modules you choose. Safe to run again: it rebuilds,
# reinstalls and restarts each one and keeps your settings.
#
#   ./install.sh                     choose from a list
#   ./install.sh --all               everything
#   ./install.sh palm-rejection      just the ones named
#   ./install.sh --list              what there is, and what is installed
#   ./install.sh --dry-run ...       say what would be installed, change nothing

set -euo pipefail

BT_PROGRAM=install
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
# shellcheck source=lib/modules.sh
source "$ROOT/lib/modules.sh"

usage() {
  cat <<USAGE
Usage: install.sh [--all | MODULE...] [--dry-run]
       install.sh --list

With no arguments in a terminal, it shows the modules and lets you choose.
Modules: $(bt_modules | tr '\n' ' ')
USAGE
}

all=false
dry=false
list=false
selected=()
for arg in "$@"; do
  case $arg in
    -h | --help)
      usage
      exit 0
      ;;
    --all) all=true ;;
    --dry-run) dry=true ;;
    --list) list=true ;;
    -*) bt_fail "unknown option: $arg" ;;
    *) selected+=("$arg") ;;
  esac
done

if $list; then
  echo "Trackpad modules:"
  echo
  bt_print_list
  exit 0
fi

[[ $EUID -ne 0 ]] || bt_fail "run as your user; it asks for sudo when it needs it"

if $all; then
  [[ ${#selected[@]} -eq 0 ]] || bt_fail "use --all or module names, not both"
  mapfile -t selected < <(bt_modules)
elif [[ ${#selected[@]} -eq 0 ]]; then
  [[ -t 0 ]] || bt_fail "nothing to install: name modules, or use --all (--list shows them)"
  mapfile -t available < <(bt_modules)
  [[ ${#available[@]} -gt 0 ]] || bt_fail "no modules found in $BT_MODULES_DIR"
  mapfile -t selected < <(bt_pick install "${available[@]}")
  if [[ ${#selected[@]} -eq 0 ]]; then
    echo "Nothing chosen."
    exit 0
  fi
else
  bt_validate "${selected[@]}"
  # Install in the modules' own order, whatever order they were typed in.
  mapfile -t selected < <(
    for name in $(bt_modules); do
      for want in "${selected[@]}"; do [[ $want == "$name" ]] && echo "$name"; done
    done | awk '!seen[$0]++'
  )
fi

for name in "${selected[@]}"; do
  echo
  echo "== $(bt_info "$name" TITLE)"
  if $dry; then
    echo "would run modules/$name/install.sh"
    continue
  fi
  "$BT_MODULES_DIR/$name/install.sh" || bt_fail "$name failed to install; the rest were not touched"
  bt_register "$name"
done

# The one command for all of them.
if ! $dry && [[ ${#selected[@]} -gt 0 ]]; then
  bt_install_command
fi

echo
if $dry; then
  echo "Nothing was changed."
else
  echo "Done. Each module has its own command; see: ./install.sh --list"
fi
