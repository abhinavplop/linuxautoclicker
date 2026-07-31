# linuxautoclicker

`linuxautoclicker` is a Qt 6 desktop application for Wayland input automation.
It provides configurable clicking, a visual and portable macro format,
physical-device recording, portal hotkeys, emergency cancellation, and
capability-aware diagnostics. It never executes macro-provided shell commands.


<img width="946" height="371" alt="image" src="https://github.com/user-attachments/assets/c3cb5a84-a753-42fe-857e-6aea0e67e98d" />

## To record a macro

- Go to Recorder tab
- Select input backend (Physical device selection from the libevdev is more reliable)
- Select recording parameters
- Then start with the button or the hotkey
- After the recording is complete you can go to the Macros tab and configure a hotkey or run as is

<img width="929" height="614" alt="image" src="https://github.com/user-attachments/assets/1c54503a-d3eb-4cd3-9146-db5a2b6a1ab3" />


## Requirements

- CMake 3.24+, a C++20 compiler
- Qt 6 Core, Widgets, DBus, Network, and Test
- libevdev and xkbcommon development packages
- `wdotool >= 0.5.3`

## Build

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
```

For an unpackaged development run, use:

```sh
./run-dev.sh
```

The wrapper starts the binary directly from `build/` and does not install
anything. Set `LAC_BUILD_DIR` if the build directory has a different name. Use
`--help` for the compositor-bindable command-line interface.



### Hyprland hotkeys

Hyprland exposes portal shortcut actions but leaves the physical key bindings
to the compositor configuration. For an installed package, add these lines to
`hyprland.conf`:

```ini
bind = CTRL SHIFT, F6, global, org.linuxautoclicker.App:toggle-autoclicker
bind = CTRL SHIFT, F7, global, org.linuxautoclicker.App:toggle-recording
bind = CTRL SHIFT, F8, global, org.linuxautoclicker.App:stop-all
```

Reload the Hyprland configuration after editing it. `hyprctl globalshortcuts`
lists the actions currently registered by running applications.

For an unpackaged development run, the host portal may not assign a stable
application namespace because the desktop entry is intentionally not
installed. Bind the versioned command-line interface instead, replacing
`/path/to/linuxautoclicker` with this checkout:

```ini
bind = CTRL SHIFT, F6, exec, /path/to/linuxautoclicker/build/linuxautoclicker --toggle-autoclicker
bind = CTRL SHIFT, F7, exec, /path/to/linuxautoclicker/build/linuxautoclicker --toggle-recording
bind = CTRL SHIFT, F8, exec, /path/to/linuxautoclicker/build/linuxautoclicker --stop-all
```

GNOME and KDE can present their own portal shortcut assignment UI instead.

Macros are JSON files with the `.lac.json` suffix. They live below
`$XDG_DATA_HOME/linuxautoclicker/scripts` and are written atomically.

## Security model

Scripts contain only the visual actions documented by the schema. Import
validation rejects unknown actions, excessive repeat counts, excessive
nesting, invalid coordinates, and unsafe timing values. Playback invokes
`wdotool` directly with an argument vector; no shell is involved. The program
does not request or elevate to root.

## Permissions

Portal capture is preferred on GNOME and KDE. Device-selective recording uses
`/dev/input/event*` and requires read access.

Recording also needs a way to read the pointer position, because Wayland has no
protocol that lets a client ask where the cursor is and evdev reports only
relative motion. `hyprctl cursorpos` is used on Hyprland and
`wdotool getmouselocation` on the KDE and GNOME backends. Where neither is
available, recorded clicks carry no coordinates and the editor asks for the
positions to be picked by hand; the diagnostics page names the source in use. The diagnostics page reports
permission failures and offers copyable setup guidance. Injection may require
portal consent, compositor protocols, or access to `/dev/uinput`, depending on
the desktop and `wdotool` backend.

## Packaging

`cpack -G DEB` and `cpack -G RPM` create native packages. An Arch `PKGBUILD`
is included under `packaging/arch`.

Licensed under the MIT License.
