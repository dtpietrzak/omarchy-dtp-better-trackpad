#!/usr/bin/env bash
# Exercise on/off/toggle/set/config/sync/simulate against a scratch copy of the settings.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
CLI="$ROOT/bin/omarchy-dtp-inertial"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
cp "$ROOT/config/inertial.conf" "$tmp/conf"
export OMARCHY_DTP_INERTIAL_CONF="$tmp/conf"
export OMARCHY_DTP_INERTIAL_DAEMON="$ROOT/build/omarchy-dtp-inertiad"
failures=0

check() {
  if ! eval "$2"; then
    echo "FAIL: $1" >&2
    failures=$((failures + 1))
  fi
}
value() { sed -n -E "s/^$1 = (.*)$/\1/p" "$tmp/conf"; }

"$CLI" off >/dev/null 2>&1
check "off sets enabled = no" '[[ $(value enabled) == no ]]'
"$CLI" on >/dev/null 2>&1
check "on sets enabled = yes" '[[ $(value enabled) == yes ]]'
"$CLI" toggle >/dev/null 2>&1
check "toggle turns it off" '[[ $(value enabled) == no ]]'
"$CLI" toggle >/dev/null 2>&1
check "toggle turns it back on" '[[ $(value enabled) == yes ]]'

"$CLI" set glide_max_ms 4321 >/dev/null
check "set changes a value" '[[ $(value glide_max_ms) == 4321 ]]'
check "set leaves comments alone" 'grep -q "^# The glide.s decay time constant" "$tmp/conf"'

before=$(cat "$tmp/conf")
check "set rejects a bad value" '! "$CLI" set glide_max_ms banana >/dev/null 2>&1'
check "set rejects the old glide_ms" '! "$CLI" set glide_ms 500 >/dev/null 2>&1'
out=$("$CLI" set glide_ms 500 2>&1 || true)
check "and says what replaced it" 'grep -q glide_min_ms <<<"$out"'
check "set rejects an out-of-range value" '! "$CLI" set gain 9999 >/dev/null 2>&1'
check "set rejects an unknown key" '! "$CLI" set nope 1 >/dev/null 2>&1'
check "set rejects a bad key name" '! "$CLI" set "a=b" 1 >/dev/null 2>&1'
check "rejected sets leave the file alone" '[[ $(cat "$tmp/conf") == "$before" ]]'

# sync reads Hyprland's scroll options; a fake hyprctl stands in for it.
cat >"$tmp/hyprctl" <<'FAKE'
#!/usr/bin/env bash
case $3 in
  input:touchpad:natural_scroll) echo '{"option": "input:touchpad:natural_scroll", "bool": true, "set": true }' ;;
  input:touchpad:scroll_factor) echo '{"option": "input:touchpad:scroll_factor", "float": 0.025000, "set": true }' ;;
  input:natural_scroll) echo '{"option": "input:natural_scroll", "bool": false, "set": false }' ;;
  input:scroll_factor) echo '{"option": "input:scroll_factor", "float": 1.000000, "set": false }' ;;
esac
FAKE
chmod +x "$tmp/hyprctl"
OMARCHY_DTP_INERTIAL_HYPRCTL="$tmp/hyprctl" "$CLI" sync >/dev/null
check "sync copies the touchpad scroll factor" '[[ $(value touchpad_scroll_factor) == 0.025000 ]]'
check "sync copies natural scrolling" '[[ $(value touchpad_natural) == yes && $(value mouse_natural) == no ]]'
check "sync copies the mouse scroll factor" '[[ $(value mouse_scroll_factor) == 1.000000 ]]'

out=$("$CLI" simulate 1200)
check "simulate describes a coast" 'grep -q "coasts for about" <<<"$out"'
"$CLI" set min_velocity 5000 >/dev/null
out=$("$CLI" simulate 1200)
check "simulate says when a flick is too slow" 'grep -q "does not coast" <<<"$out"'

# calibrate: thresholds from three sets of measured speeds, without a touchpad.
printf '%s\n' 40 60 80 90 100 120 140 150 160 180 >"$tmp/careful"
printf 'flick: %s px/s (v 1, h 0), time constant 600 ms, about 2000 ms in all\n' 400 500 600 700 800 900 >"$tmp/gentle"
printf 'lift: %s px/s, no coast\n' 2000 >"$tmp/liftline"
printf '%s\n' 2000 2400 2800 3000 3200 3640 >"$tmp/hard"
out=$("$CLI" calibrate --from "$tmp/careful" "$tmp/gentle" "$tmp/hard")
check "calibrate puts min_velocity between careful scrolling and gentle flicks" 'grep -q "^min_velocity = 33[0-9]$" <<<"$out"'
check "and max_velocity at the hardest flicks, rounded up" 'grep -q "^max_velocity = 3700$" <<<"$out"'
check "and shows what it measured" 'grep -q "careful scrolling" <<<"$out" && grep -q "hard flicks" <<<"$out"'
check "log lines and bare numbers are both read" '[[ $(source <(sed -n "/^speeds_in()/,/^}/p" "$CLI"); speeds_in "$tmp/gentle" "$tmp/liftline" "$tmp/careful" | wc -l) == 17 ]]'
printf '%s\n' 100 120 140 >"$tmp/c2"
printf '%s\n' 100 120 140 >"$tmp/g2"
out=$("$CLI" calibrate --from "$tmp/c2" "$tmp/g2" "$tmp/hard")
check "calibrate says so when careful scrolling and flicks overlap" 'grep -q "overlap" <<<"$out"'
check "calibrate refuses too few measurements" '! "$CLI" calibrate --from "$tmp/c2" "$tmp/liftline" "$tmp/hard" >/dev/null 2>&1'
before=$(cat "$tmp/conf")
"$CLI" calibrate --from "$tmp/careful" "$tmp/gentle" "$tmp/hard" >/dev/null
check "calibrate --from only suggests, it never saves" '[[ $(cat "$tmp/conf") == "$before" ]]'

# The on-screen debugger: debug on/off set the config and start/stop the overlay.
mkdir -p "$tmp/overlay"
echo "// overlay" >"$tmp/overlay/shell.qml"
cat >"$tmp/quickshell" <<'FAKE'
#!/usr/bin/env bash
echo "$*" >>"$QS_LOG"
FAKE
chmod +x "$tmp/quickshell"
export QS_LOG="$tmp/qs.log" OMARCHY_DTP_INERTIAL_QUICKSHELL="$tmp/quickshell" OMARCHY_DTP_INERTIAL_OVERLAY="$tmp/overlay"
: >"$QS_LOG"
"$CLI" debug on >/dev/null 2>&1
check "debug on turns the overlay setting on" '[[ $(value overlay) == yes ]]'
check "and starts the overlay once, with no duplicates, in the background" '[[ $(cat "$QS_LOG") == "-p $tmp/overlay -n -d" ]]'
check "debug status says on" '"$CLI" debug status | grep -q on'
: >"$QS_LOG"
"$CLI" debug off >/dev/null 2>&1
check "debug off turns the setting off" '[[ $(value overlay) == no ]]'
check "and stops the overlay" '[[ $(cat "$QS_LOG") == "kill -p $tmp/overlay" ]]'
check "debug status says off" '"$CLI" debug status | grep -q off'
check "debug with a bad argument fails" '! "$CLI" debug sideways >/dev/null 2>&1'
rm "$tmp/overlay/shell.qml"
check "debug on says so when the overlay is not installed" '! "$CLI" debug on >/dev/null 2>&1'
check "and does not turn the setting on" '[[ $(value overlay) == no ]]'

# The overlay reads these names; the daemon must write every one of them.
sample=$("$ROOT/build/omarchy-dtp-inertiad" --sample-stats)
check "the sample stats are valid JSON" 'python3 -m json.tool <<<"$sample" >/dev/null'
missing=$(SAMPLE="$sample" python3 - "$ROOT/overlay/shell.qml" <<'PY'
import json, os, re, sys
stats = json.loads(os.environ["SAMPLE"])
qml = open(sys.argv[1]).read()
groups = {"s": stats, "last": stats["last"], "coast": stats["coast"], "settings": stats["settings"], "modelData": stats["history"][0]}
missing = []
for owner, keys in groups.items():
    prefix = r"root\.s\." if owner == "s" else (r"modelData\." if owner == "modelData" else r"root\.s\.%s\." % owner)
    for name in set(re.findall(prefix + r"(\w+)", qml)):
        if owner == "s" and name in groups and name != "s":
            continue  # a nested group, checked on its own
        if name not in keys:
            missing.append(owner + "." + name)
print(" ".join(sorted(missing)))
PY
)
check "every number the overlay reads is one the daemon writes (missing: $missing)" '[[ -z $missing ]]'

if ((failures)); then
  echo "$failures failure(s)" >&2
  exit 1
fi
echo "cli: all tests passed"
