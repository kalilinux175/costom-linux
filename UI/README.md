# HELM

A spaceship-console desktop for Linux (Wayland), in the spirit of
[DEsk](https://github.com/fyzugx/DEsk) -- a desktop drawn as a place instead of a
pile of rectangles. DEsk is a walnut desk; HELM is the bridge of a ship.

| DEsk                    | HELM                                              |
| ----------------------- | ------------------------------------------------- |
| Windows are paper       | Windows are bulkhead panels with neon-framed title strips |
| The drawer is the dock  | The dock is a hangar bay, one numbered bay per app |
| The room is ray-traced  | The sky is a starfield with a faint helm dial      |
| The clock               | Top HUD: radar sweep, stardate, power cell         |

It is a small, single-file wlroots compositor (`src/helm.c`, ~1900 lines of C)
written to be read and modified.

## What works

- xdg-shell windows with server-side decorations (title, maximize, close), move,
  edge/corner resize, maximize, fullscreen, popups and menus
- xdg-decoration and KDE server-decoration negotiation (GTK and Qt apps get the HELM frame)
- Top HUD with radar, contact (window) count, stardate clock, battery
- Hangar dock with hover highlight, click to launch, `Super+1..9` shortcuts
- Multiple monitors, HiDPI scaling for all HELM-drawn UI
- Clipboard (including primary selection and wl-clipboard), screenshots via `grim`
  (wlr-screencopy), xdg-output, viewporter
- VT switching (`Ctrl+Alt+F1..F12`)
- Config file, autostart script, session file for display managers

Not implemented yet: layer-shell (so no waybar, fuzzel or wofi; use the hangar dock
to launch apps), XWayland, idle/lock,
virtual keyboard, tablet input, window minimizing, workspaces.

## Keys

| Key                          | Action                         |
| ---------------------------- | ------------------------------ |
| `Super+Enter`                | terminal                       |
| `Super+Space`                | your `launcher` command (unset by default) |
| `Super+1` ... `Super+9`      | launch hangar bay N            |
| `Super+D`                    | show / hide the dock           |
| `Super+Q`                    | close window                   |
| `Super+M`                    | maximize / restore             |
| `Super+F`                    | fullscreen / restore           |
| `Super+Tab`                  | cycle windows                  |
| `Super` + left-drag          | move window                    |
| `Super` + right-drag         | resize window                  |
| `Super+Esc`                  | quit HELM                      |
| `Ctrl+Alt+F1..F12`           | switch VT                      |

## Build

Needs wlroots 0.17 or 0.18, wayland, wayland-protocols, xkbcommon, cairo,
pixman, libdrm, meson and ninja.

```sh
# Debian 13 / Ubuntu (wlroots 0.17 on 24.04; Debian 13 ships 0.18)
sudo apt install meson ninja-build pkg-config libwlroots-dev libwayland-dev \
     wayland-protocols libxkbcommon-dev libcairo2-dev libpixman-1-dev libdrm-dev

# Arch (check that your wlroots version is 0.17 or 0.18; Arch may be newer)
sudo pacman -S meson wlroots wayland-protocols libxkbcommon cairo pixman libdrm

./install.sh          # builds and installs to /usr/local, copies a config to ~/.config/helm
```

Or by hand:

```sh
meson setup build && ninja -C build
./build/helm -s foot        # run inside an existing Wayland/X11 session as a window
```

Then pick **Helm** from your login screen (GDM / SDDM / LightDM), or run `helm`
from a TTY.

Flags: `-s CMD` run CMD at start, `-c FILE` config file, `-v` / `-d` verbose / debug
logging, `--version`.

Recommended companions: `foot` (terminal), `grim` + `slurp` (screenshots), a
browser and a file manager of your choice. HELM does not depend on any of them.

## Make it yours

Everything personal lives in `~/.config/helm/helm.conf`:

```ini
terminal = foot
launcher =
font     = monospace

accent = #19e6ff     # frames, HUD, dock, helm dial
alert  = #ff3b6b     # close buttons, low power
panel  = #050b16     # dark fill

dock = TERMINAL | foot
dock = BROWSER  | firefox
dock = MAIL     | thunderbird
```

Try a red-alert ship with `accent = #ff3b3b` and `alert = #ffd84a`, or a
retro-amber console with `accent = #ffb000`, `panel = #120a00`.

`~/.config/helm/autostart` (any executable file) runs when HELM starts: put your
wallpaper-less life here, e.g. `nm-applet &`, `mako &`, `~/bin/set-keyboard-layout`.

Keyboard layout comes from the standard `XKB_DEFAULT_LAYOUT`,
`XKB_DEFAULT_VARIANT` and `XKB_DEFAULT_OPTIONS` environment variables.

### Changing the design in code

All the drawing is plain cairo in `src/helm.c`, one function per element:

| Function              | Draws                                          |
| --------------------- | ---------------------------------------------- |
| `draw_background()`   | gradient sky, nebulae, helm dial, stars        |
| `hud_draw()`          | top bar, radar, stardate, power cell           |
| `dock_draw()`         | hangar frame and bays                          |
| `view_draw_titlebar()`| window title strip, buttons, chamfered corners |

The sizes (`HUD_H`, `TITLE_H`, `BORDER`, `DOCK_*`) are `#define`s at the top of the
file. Window frames are three `wlr_scene_rect`s plus one cairo-drawn title strip,
so a different frame style is a change to `view_update_decor()` and
`view_draw_titlebar()`.

## Notes on versions

HELM compiles against wlroots 0.17 and 0.18 using `WLR_VERSION_MINOR` guards for
the handful of API differences (backend creation, `xdg_shell` signals,
`output_layout_create`, pointer axis). It was compile-tested and run headless
(pixman renderer, screenshots via grim) against 0.17.1. The 0.18 branches are
written from the 0.18 API but have not been compiled yet, and wlroots 0.19 is not
supported. Input handling (pointer drags, dock clicks, key bindings) was written
carefully but not exercised in the headless test, which has no input devices, so
expect to shake out small bugs on real hardware.

## Credits

Inspired by DEsk by fyzugx (MIT). HELM shares no code with it. The window
management skeleton follows wlroots' `tinywl` example (MIT).

## License

MIT
