#!/usr/bin/env bash
# Finding and describing the modules, shared by install.sh and uninstall.sh.
#
# A module is a folder under modules/ with a module.info file, an install.sh and
# an uninstall.sh. Nothing here knows about any module in particular.

BT_ROOT="${BETTER_TRACKPAD_ROOT:-$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)}"
BT_MODULES_DIR="${BETTER_TRACKPAD_MODULES_DIR:-$BT_ROOT/modules}"
BT_SYSTEMD_DIR="${BETTER_TRACKPAD_SYSTEMD_DIR:-/etc/systemd/system}"
BT_PREFIX="${BETTER_TRACKPAD_PREFIX:-/usr/local}"
BT_CONF_DIR="${BETTER_TRACKPAD_CONF_DIR:-/etc/omarchy-dtp-better-trackpad}"
BT_REGISTRY="$BT_CONF_DIR/modules"
# Empty in tests, which write to a scratch folder instead of the system.
BT_SUDO="${BETTER_TRACKPAD_SUDO-sudo}"

bt_fail() {
  echo "${BT_PROGRAM:-better-trackpad}: $*" >&2
  exit 1
}

# Module names in install order (ORDER, then name).
bt_modules() {
  local info dir name order
  for info in "$BT_MODULES_DIR"/*/module.info; do
    [[ -f $info ]] || continue
    dir=$(dirname "$info")
    name=$(basename "$dir")
    order=$(bt_info "$name" ORDER)
    printf '%s %s\n' "${order:-50}" "$name"
  done | sort -k1,1n -k2,2 | cut -d' ' -f2
}

# One value from a module's module.info, read in a subshell so it can't leak.
bt_info() {
  local name=$1 key=$2
  (
    # shellcheck disable=SC1090
    source "$BT_MODULES_DIR/$name/module.info"
    printf '%s' "${!key:-}"
  )
}

bt_exists() {
  [[ -f $BT_MODULES_DIR/$1/module.info && -x $BT_MODULES_DIR/$1/install.sh ]]
}

bt_installed() {
  local service
  service=$(bt_info "$1" SERVICE)
  [[ -n $service && -f $BT_SYSTEMD_DIR/$service ]]
}

bt_running() {
  local service
  service=$(bt_info "$1" SERVICE)
  [[ -n $service ]] && systemctl is-active --quiet "$service" 2>/dev/null
}

bt_state() {
  if ! bt_installed "$1"; then
    echo "not installed"
  elif bt_running "$1"; then
    echo "installed, running"
  else
    echo "installed, not running"
  fi
}

# Check every name is a real module; prints the first bad one and fails.
bt_validate() {
  local name
  for name in "$@"; do
    bt_exists "$name" || bt_fail "no such module: $name (see --list)"
  done
}

bt_print_list() {
  local name
  for name in $(bt_modules); do
    printf '  %-16s %s\n' "$name" "$(bt_info "$name" TITLE)"
    printf '  %-16s %s\n' "" "$(bt_info "$name" DESCRIPTION)"
    printf '  %-16s %s\n\n' "" "$(bt_state "$name")"
  done
}

# Let the user choose among the given module names. Prints the chosen names,
# one per line, in install order. Reads from the terminal; q or EOF chooses none.
#   bt_pick <verb> <name...>
bt_pick() {
  local verb=$1
  shift
  local names=("$@") chosen=() i answer tok

  for i in "${!names[@]}"; do chosen[i]=1; done
  while true; do
    {
      echo
      echo "Choose what to $verb:"
      echo
      for i in "${!names[@]}"; do
        printf '  [%s] %d  %-20s %s\n' "$([[ ${chosen[i]} == 1 ]] && echo x || echo ' ')" "$((i + 1))" \
          "$(bt_info "${names[i]}" TITLE)" "($(bt_state "${names[i]}"))"
        printf '          %s\n' "$(bt_info "${names[i]}" DESCRIPTION)"
      done
      echo
      echo "Type numbers to switch them on or off, a for all, n for none."
      echo "Press Enter to $verb the ones marked, or q to quit."
    } >&2
    read -r -p "> " answer || return 0
    case $answer in
      "")
        for i in "${!names[@]}"; do [[ ${chosen[i]} == 1 ]] && echo "${names[i]}"; done
        return 0
        ;;
      q | Q) return 0 ;;
      a | A) for i in "${!names[@]}"; do chosen[i]=1; done ;;
      n | N) for i in "${!names[@]}"; do chosen[i]=0; done ;;
      *)
        for tok in $answer; do
          if [[ $tok =~ ^[0-9]+$ ]] && ((tok >= 1 && tok <= ${#names[@]})); then
            chosen[tok - 1]=$((1 - chosen[tok - 1]))
          else
            echo "Not a choice: $tok" >&2
          fi
        done
        ;;
    esac
  done
}

# ---- The omarchy-dtp-better-trackpad command and its list of installed modules --------

# Remember that a module is installed, so the command can report on it.
bt_register() {
  local name=$1
  $BT_SUDO install -d -m755 "$BT_CONF_DIR"
  if ! grep -qx "$name" "$BT_REGISTRY" 2>/dev/null; then
    echo "$name" | $BT_SUDO tee -a "$BT_REGISTRY" >/dev/null
  fi
}

bt_unregister() {
  local name=$1 tmp
  [[ -f $BT_REGISTRY ]] || return 0
  tmp=$(mktemp)
  grep -vx "$name" "$BT_REGISTRY" >"$tmp" || true
  $BT_SUDO install -m644 "$tmp" "$BT_REGISTRY"
  rm -f "$tmp"
}

bt_install_command() {
  $BT_SUDO install -Dm755 "$BT_ROOT/bin/omarchy-dtp-better-trackpad" "$BT_PREFIX/bin/omarchy-dtp-better-trackpad"
  echo
  echo "One command for all of them: omarchy-dtp-better-trackpad"
}

# With no modules left, the command and its list have nothing to do.
bt_cleanup_command() {
  if [[ ! -s $BT_REGISTRY ]]; then
    $BT_SUDO rm -f "$BT_PREFIX/bin/omarchy-dtp-better-trackpad" "$BT_REGISTRY"
    $BT_SUDO rmdir "$BT_CONF_DIR" 2>/dev/null || true
  fi
}
