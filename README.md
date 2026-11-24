# omarchy-dtp-better-trackpad

Better trackpad behavior for Omarchy on a MacBook, as parts you choose. Install the ones you want; each works on its own and none gets in the way of another.

| Module | What it does |
| --- | --- |
| [Palm rejection](modules/palm-rejection/README.md) | Apple-style palm rejection. A palm resting on the corner is ignored; the finger reaching for the pointer still works. |
| [Inertial scrolling](modules/inertial/README.md) | Two-finger scrolling keeps gliding after your fingers lift, in every app at once, tuned in one place. |

More will be added here. See "Adding a module".

## Install

```bash
git clone https://github.com/dtpietrzak/omarchy-dtp-better-trackpad.git
cd omarchy-dtp-better-trackpad
./install.sh
```

In a terminal that shows the modules and lets you choose which to install. Or say what you want:

```bash
./install.sh --all                      # everything
./install.sh palm-rejection inertial    # just these
./install.sh --list                     # what there is, and what is installed
./install.sh --dry-run --all            # say what would happen, change nothing
```

It is safe to run again: each module rebuilds, reinstalls and restarts, and keeps your settings. That is also how you update, or add a module later.

Each module installs its own pieces with sudo (a small root daemon and a systemd service; see its README for exactly what). Nothing runs that you did not choose.

## One command

```bash
omarchy-dtp-better-trackpad                         # one line per installed module
omarchy-dtp-better-trackpad inertial set gain 1.3   # tune inertial scrolling
omarchy-dtp-better-trackpad inertial monitor
omarchy-dtp-better-trackpad palm-rejection off
omarchy-dtp-better-trackpad inertial --help         # a module's own commands
```

Everything after a module's name goes straight to that module's command, so there is one thing to remember. The modules' own commands (`omarchy-dtp-inertial`, `omarchy-dtp-palm-rejection`) still work and do exactly the same.

## Uninstall

```bash
./uninstall.sh                  # choose from what is installed
./uninstall.sh --all            # everything
./uninstall.sh inertial         # just this one
./uninstall.sh --keep-config    # keep the settings files
```

The trackpad is back to stock as soon as a module's service stops.

## Coming from the separate projects

`omarchy-dtp-palm-rejection` and `omarchy-dtp-inertial` were the first two modules here. The commands, settings files and services keep their names, so if you installed either one, running `./install.sh` from this repository updates it in place, keeps your settings, and adds the `omarchy-dtp-better-trackpad` command.

## Development

```bash
make test    # every module's tests, then the installer's
make         # build every module
```

### Adding a module

A module is a folder in `modules/` with:

| File | Purpose |
| --- | --- |
| `module.info` | `NAME`, `TITLE`, `DESCRIPTION`, `ORDER` (install order), `SERVICE` (its systemd unit; the module counts as installed when that unit is), `COMMAND` (must be `omarchy-dtp-<name>`; `omarchy-dtp-better-trackpad <name> ...` runs it) |
| `install.sh` | Build and install the module. Safe to run again. Takes no arguments. |
| `uninstall.sh` | Remove it. Accepts `--keep-config`. |
| `Makefile` | A `test` target, if it has tests. |
| `README.md` | What it does, how it works, how to tune it. |

Its command should answer `status` with the first line saying whether it is on, which is what `omarchy-dtp-better-trackpad` shows for it.

The installer finds modules by looking for `module.info`, so nothing else needs to change. `tests/installer-test.sh` checks that every module follows this.

Work happens on `dev`; `main` only moves for a release.
