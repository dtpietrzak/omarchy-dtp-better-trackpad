# Inertial scrolling (a module of omarchy-dtp-better-trackpad)

Momentum for two-finger touchpad scrolling on Omarchy, for every app at once.

Wayland compositors and most toolkits stop scrolling the instant your fingers lift. macOS and phones keep going and glide to a stop. Fixing that in each app and plugin means fixing it dozens of times, differently. This does it once, below the apps, so you tune it in one place.

## How it works

A small daemon sits between the touchpad and Hyprland, the way the palm-rejection module does:

- It takes over the touchpad (or the palm-rejection module's virtual one, when that is installed) and copies every event to a virtual touchpad with ` (inertial)` added to its name. Hyprland uses that one.
- While you scroll it only copies, and keeps track of your speed.
- When two scrolling fingers lift, the virtual touchpad doesn't lift them. It keeps two virtual fingers down, moving the way yours were going and slowing down smoothly, and lifts them once they have come to rest.
- Touching the touchpad stops the glide at once.

To libinput, Hyprland and every app, that is simply two fingers scrolling and slowing to a stop. Every app gets exactly the same input, and no app is treated differently. Apps that coast by themselves (GTK, Firefox) see the scroll end at rest, so they don't add a second glide on top. Apps that don't coast (Qt, terminals) get it anyway, because to them it is still scrolling.

The virtual touchpad is the real one with `room_mm` (1 m) of extra surface on every side, so the virtual fingers have room to travel. If a glide still reaches the edge, the fingers hold still, lift, land on the far side and carry on. Before lifting in the middle of a glide they hold still for `settle_ms` and make one tiny movement, so apps that coast by themselves see the scroll end at rest.

If the daemon stops, the kernel gives the touchpad back and scrolling is exactly as stock. If palm rejection is turned off with `omarchy-dtp-palm-rejection off`, this sits on a silent touchpad until palm rejection is back on, so inertial scrolling is off with it for now.

## Requirements

- Omarchy on Hyprland, with a touchpad libinput understands.
- `base-devel`, `libevdev` and `libinput` to build it. `install.sh` installs them if they are missing.
- Your user in the `wheel` group, which Omarchy sets up, to change settings without sudo.

## Install

This is a module of [omarchy-dtp-better-trackpad](../../README.md). From its folder:

```bash
git clone https://github.com/dtpietrzak/omarchy-dtp-better-trackpad.git
cd omarchy-dtp-better-trackpad
./install.sh inertial            # or ./install.sh and choose from the list
```

It builds the daemon, runs the tests, and installs (with sudo):

| File | Purpose |
| --- | --- |
| `/usr/local/bin/omarchy-dtp-inertiad` | The daemon |
| `/usr/local/bin/omarchy-dtp-inertial` | The on/off and tuning command |
| `/etc/systemd/system/omarchy-dtp-inertial.service` | Starts it at boot and restarts it if it stops |
| `/usr/local/share/omarchy-dtp-inertial/overlay/shell.qml` | The on-screen debugger |
| `/etc/udev/rules.d/90-omarchy-dtp-inertial.rules` | Marks the virtual touchpad as built in |
| `/etc/omarchy-dtp-inertial/inertial.conf` | Settings, writable by `wheel` |

On first install it also copies your Hyprland touchpad scroll factor into the settings file, so the speeds in the settings are the pixels you see. Run `omarchy-dtp-inertial sync` again if you change those in Hyprland.

It needs root because it takes over the touchpad and creates a virtual one. The service is locked down to just that: no network, no home folder, no capabilities.

## Tuning

```bash
omarchy-dtp-inertial set glide_max_ms 4000   # the glide of a hard flick
omarchy-dtp-inertial set gain 1.3       # how far it carries
omarchy-dtp-inertial simulate 1200      # see a whole coast, without touching anything
omarchy-dtp-inertial calibrate          # measure your own flicks and set min_velocity and max_velocity
omarchy-dtp-inertial monitor            # watch your real flicks live
```

The settings file reloads the moment it is saved. The two that matter:

- **`glide_min_ms` and `glide_max_ms`** are the glide's decay time constant (the time for the speed to fall to about a third, so the whole glide lasts three or four times this) for the gentlest flick that coasts and for the hardest. In between it is a straight line in the flick's speed when your fingers lift (pixels per second). Longer is floatier.
- **`gain`** is how far it carries. 1.0 keeps going about as far as your fingers were going.

`min_velocity` keeps slow, careful scrolling exact (no coasting), and is the flick speed that gets `glide_min_ms`. `max_velocity` stops a wild swipe running away, and is the speed that gets `glide_max_ms`: set it a little above your hardest flick to make the top of the line reachable. Speeds are in screen pixels per second, as Hyprland scales your touchpad, so they mean the same on any touchpad. Use `monitor` to see what your flicks reach.

## The on-screen debugger

```bash
omarchy-dtp-inertial debug on     # a panel appears in the top-right corner
omarchy-dtp-inertial debug off
```

While you scroll it shows the scroll in progress, live, and when you lift it keeps a summary of that whole scroll on screen until the next one starts (a light flick is over too fast to read as it happens), with the recent scrolls listed under it. Live: the state (idle, scrolling or coasting); your finger speed against the `min_velocity` and `max_velocity` marks; the touchpad events a second; and for the last lift its release speed, whether it coasts, the time constant it got, where it sits on the glide line (0% is the gentlest flick that coasts, 100% the hardest) and how far it moved the page. While coasting it adds the current speed, the time and the distance so far. At the bottom are the settings in force and your last few release speeds, green when they coasted.

It is a small click-through panel drawn by Quickshell, and it only reads numbers the daemon writes to `/run/omarchy-dtp-inertial/stats.json` while `overlay = yes`. It never touches the scrolling. If the panel says "no data" or "stale", the daemon isn't running or is an older version: run `install.sh` again.

## Commands

```
omarchy-dtp-inertial on | off | toggle   Turn it on or off
omarchy-dtp-inertial status              Is it on, and the recent log
omarchy-dtp-inertial debug on | off         Show live stats in the top-right corner
omarchy-dtp-inertial calibrate           Measure your flicks, suggest the thresholds
omarchy-dtp-inertial monitor             Each flick, live
omarchy-dtp-inertial simulate [px/s]     A coast with the current settings
omarchy-dtp-inertial set <key> <value>   Change a setting
omarchy-dtp-inertial config              Print the settings
omarchy-dtp-inertial sync                Copy Hyprland's scroll settings
omarchy-dtp-inertial devices             List the touchpads it would follow
```

## Uninstall

```bash
./uninstall.sh                 # remove everything
./uninstall.sh --keep-config   # keep your settings
```

## Development

```bash
make test    # the momentum core and the command, with made-up numbers
make         # build/omarchy-dtp-inertiad
```

The momentum itself (`src/momentum.c`) has no devices or clocks in it, so it is tested with made-up flicks. `omarchy-dtp-inertiad --simulate` runs the same code to show a coast.
