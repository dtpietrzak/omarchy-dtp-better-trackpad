#!/usr/bin/env bash
# The installer and uninstaller against made-up modules: which get chosen, in what
# order, what they are told, and that a wrong name changes nothing.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
export BETTER_TRACKPAD_MODULES_DIR="$tmp/modules"
export BETTER_TRACKPAD_SYSTEMD_DIR="$tmp/systemd"
export BETTER_TRACKPAD_PREFIX="$tmp/prefix"
export BETTER_TRACKPAD_CONF_DIR="$tmp/etc"
export BETTER_TRACKPAD_SUDO=
mkdir -p "$tmp/systemd" "$tmp/prefix/bin"
log="$tmp/log"
: >"$log"
failures=0

check() {
  if ! eval "$2"; then
    echo "FAIL: $1" >&2
    failures=$((failures + 1))
  fi
}

# Three modules; "zeta" has the lowest ORDER so it installs first, though it sorts last.
make_module() {
  local name=$1 order=$2
  mkdir -p "$tmp/modules/$name"
  cat >"$tmp/modules/$name/module.info" <<INFO
NAME=$name
TITLE="Module $name"
DESCRIPTION="Does $name things."
ORDER=$order
SERVICE=omarchy-test-$name.service
INFO
  printf '#!/usr/bin/env bash\necho "install %s" >>"%s"\n' "$name" "$log" >"$tmp/modules/$name/install.sh"
  printf '#!/usr/bin/env bash\necho "uninstall %s${*:+ $*}" >>"%s"\n' "$name" "$log" >"$tmp/modules/$name/uninstall.sh"
  chmod +x "$tmp/modules/$name/install.sh" "$tmp/modules/$name/uninstall.sh"
}
make_module alpha 20
make_module beta 30
make_module zeta 10

run() { "$ROOT/$1" "${@:2}" </dev/null 2>&1; }

out=$(run install.sh --list)
check "list names every module" 'grep -q alpha <<<"$out" && grep -q beta <<<"$out" && grep -q zeta <<<"$out"'
check "list shows what each does" 'grep -q "Does alpha things" <<<"$out"'
check "list says nothing is installed yet" '! grep -q "installed, " <<<"$out" && grep -q "not installed" <<<"$out"'

touch "$tmp/systemd/omarchy-test-beta.service"
out=$(run install.sh --list)
check "list marks an installed module" 'grep -A2 "beta" <<<"$out" | grep -q "installed, "'

: >"$log"
run install.sh --all >/dev/null
check "--all installs every module in ORDER" '[[ $(tr "\n" " " <"$log") == "install zeta install alpha install beta " ]]'

: >"$log"
run install.sh beta zeta >/dev/null
check "names install in the modules' order, not the typed order" '[[ $(tr "\n" " " <"$log") == "install zeta install beta " ]]'

: >"$log"
run install.sh alpha alpha >/dev/null
check "a repeated name installs once" '[[ $(cat "$log") == "install alpha" ]]'

: >"$log"
check "an unknown name fails" '! run install.sh alpha nope >/dev/null'
check "and installs nothing, not even the good ones" '[[ ! -s $log ]]'

check "no arguments and no terminal is an error, not a guess" '! run install.sh >/dev/null'
check "--all with names is an error" '! run install.sh --all alpha >/dev/null'
check "an unknown option is an error" '! run install.sh --bogus >/dev/null'

: >"$log"
out=$(run install.sh --dry-run --all)
check "--dry-run installs nothing" '[[ ! -s $log ]]'
check "--dry-run says what it would do" 'grep -q "would run modules/alpha/install.sh" <<<"$out"'

# The chooser: everything starts marked; numbers switch, a/n mark all/none, Enter accepts.
pick() { printf '%s' "$1" | bash -c 'source "$1/lib/modules.sh"; bt_pick install zeta alpha beta' _ "$ROOT" 2>/dev/null; }
check "Enter alone chooses everything, in order" '[[ $(pick $'"'"'\n'"'"' | tr "\n" " ") == "zeta alpha beta " ]]'
check "a number switches one off" '[[ $(pick $'"'"'1\n\n'"'"' | tr "\n" " ") == "alpha beta " ]]'
check "the same number again switches it back on" '[[ $(pick $'"'"'1 1\n\n'"'"' | tr "\n" " ") == "zeta alpha beta " ]]'
check "n clears, then numbers pick" '[[ $(pick $'"'"'n\n3\n\n'"'"' | tr "\n" " ") == "beta " ]]'
check "q chooses nothing" '[[ -z $(pick $'"'"'q\n'"'"') ]]'
check "closing the input chooses nothing" '[[ -z $(pick "") ]]'
check "a bad number is ignored" '[[ $(pick $'"'"'9 2\n\n'"'"' | tr "\n" " ") == "zeta beta " ]]'

# The one command: installing records the module and installs it; uninstalling undoes that.
reg="$tmp/etc/modules"
rm -rf "$tmp/etc" "$tmp/prefix/bin/omarchy-dtp-better-trackpad"  # earlier installs registered everything
: >"$log"
run install.sh alpha >/dev/null
check "installing registers the module" '[[ $(cat "$reg") == "alpha" ]]'
check "and installs the omarchy-dtp-better-trackpad command" '[[ -x $tmp/prefix/bin/omarchy-dtp-better-trackpad ]]'
run install.sh alpha zeta >/dev/null
check "registering twice lists it once" '[[ $(sort "$reg" | tr "\n" " ") == "alpha zeta " ]]'

# The command passes everything after a module's name to that module's own command.
cat >"$tmp/prefix/bin/omarchy-dtp-alpha" <<'CMD'
#!/usr/bin/env bash
if [[ ${1:-} == status ]]; then echo "Alpha: on"; seq 1 20000; else echo "alpha got: $*"; fi
CMD
chmod +x "$tmp/prefix/bin/omarchy-dtp-alpha"
export BETTER_TRACKPAD_REGISTRY="$reg"
BT="$tmp/prefix/bin/omarchy-dtp-better-trackpad"
export PATH="$tmp/prefix/bin:$PATH"
out=$("$BT" alpha set gain 1.3)
check "a module's command gets the rest of the line" '[[ $out == "alpha got: set gain 1.3" ]]'
out=$("$BT" status)
check "status shows each module's first status line, once" '[[ $(grep -c "^alpha " <<<"$out") == 1 ]] && grep -q "^alpha .*Alpha: on" <<<"$out" && ! grep -q "20000" <<<"$out"'
check "status notices a module whose command is missing" 'grep -q "^zeta .*not found" <<<"$out"'
check "list prints the installed modules" '[[ $("$BT" list | sort | tr "\n" " ") == "alpha zeta " ]]'
check "an unknown module is an error" '! "$BT" nope >/dev/null 2>&1'
check "a module name can't be a path" '! "$BT" ../bin/sh >/dev/null 2>&1'

run uninstall.sh alpha >/dev/null
check "uninstalling unregisters the module" '[[ $(cat "$reg") == "zeta" ]]'
check "and keeps the command while another module is installed" '[[ -x $BT ]]'
run uninstall.sh zeta >/dev/null
check "removing the last module removes the command" '[[ ! -e $BT && ! -e $reg ]]'

# A failing module stops the run and says which.
cat >"$tmp/modules/alpha/install.sh" <<'FAIL'
#!/usr/bin/env bash
exit 1
FAIL
: >"$log"
check "a failing module fails the run" '! run install.sh --all >/dev/null'
check "and later modules are not touched" '[[ $(cat "$log") == "install zeta" ]]'
printf '#!/usr/bin/env bash\necho "install alpha" >>"%s"\n' "$log" >"$tmp/modules/alpha/install.sh"

# Uninstall: only installed modules, with --keep-config passed through.
touch "$tmp/systemd/omarchy-test-alpha.service"
: >"$log"
run uninstall.sh --all >/dev/null
check "uninstall --all removes only what is installed" '[[ $(tr "\n" " " <"$log") == "uninstall alpha uninstall beta " ]]'

: >"$log"
run uninstall.sh --keep-config beta >/dev/null
check "--keep-config reaches the module" '[[ $(cat "$log") == "uninstall beta --keep-config" ]]'

: >"$log"
check "uninstalling an unknown module fails" '! run uninstall.sh nope >/dev/null'
rm -f "$tmp/systemd/"*.service
out=$(run uninstall.sh --all)
check "with nothing installed it says so" 'grep -q "Nothing is installed" <<<"$out"'

# The real modules each follow the contract the installer relies on.
unset BETTER_TRACKPAD_MODULES_DIR
for dir in "$ROOT"/modules/*/; do
  name=$(basename "$dir")
  check "$name has module.info, install.sh and uninstall.sh" '[[ -f $dir/module.info && -x $dir/install.sh && -x $dir/uninstall.sh ]]'
  check "$name's module.info names a service and a command" 'grep -q "^SERVICE=" "$dir/module.info" && grep -q "^COMMAND=" "$dir/module.info"'
  check "$name's COMMAND is omarchy-dtp-$name, which the one command relies on" '[[ $(sed -n "s/^COMMAND=//p" "$dir/module.info") == "omarchy-dtp-$name" ]]'
  check "$name's service file exists" '[[ -f $dir/system/$(sed -n "s/^SERVICE=//p" "$dir/module.info") ]]'
done

if ((failures)); then
  echo "$failures failure(s)" >&2
  exit 1
fi
echo "installer: all tests passed"
