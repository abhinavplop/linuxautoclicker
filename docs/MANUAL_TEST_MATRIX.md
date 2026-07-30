# Release test matrix

Run this checklist on real Wayland sessions before publishing a release.
Record the compositor version, portal implementation/version, `wdotool
capabilities` output, and any deviation in the release issue.

| Area | Hyprland | Sway | GNOME 46+ | Plasma 6 |
|---|---:|---:|---:|---:|
| Capability probe and actionable failure | ☐ | ☐ | ☐ | ☐ |
| Portal consent and session restoration | ☐ | ☐ | ☐ | ☐ |
| Selected evdev device capture | ☐ | ☐ | ☐ | ☐ |
| Permission-denied onboarding and recheck | ☐ | ☐ | ☐ | ☐ |
| Key, chord, text, click, double-click | ☐ | ☐ | ☐ | ☐ |
| Vertical and horizontal scrolling | ☐ | ☐ | ☐ | ☐ |
| Drag with held button cleanup | ☐ | ☐ | ☐ | ☐ |
| Absolute multi-monitor pointer mapping | ☐ | ☐ | ☐ | ☐ |
| Missing-screen playback block and remap | ☐ | ☐ | ☐ | ☐ |
| GlobalShortcuts controls and macro shortcut | ☐ | ☐ | ☐ | ☐ |
| Compositor-bindable CLI fallbacks | ☐ | ☐ | ☐ | ☐ |
| Hide, launcher reopen, tray where available | ☐ | ☐ | ☐ | ☐ |
| Secondary-instance command forwarding | ☐ | ☐ | ☐ | ☐ |
| Immediate emergency stop during every action | ☐ | ☐ | ☐ | ☐ |
| No queued input after stop | ☐ | ☐ | ☐ | ☐ |
| No stuck buttons or modifier keys | ☐ | ☐ | ☐ | ☐ |
| Native and raw-trace import; native export | ☐ | ☐ | ☐ | ☐ |

For each desktop, test portal capture and native evdev capture separately.
Use two monitors with different logical scales and with one monitor at a
negative compositor coordinate. Disconnect the recorded monitor before one
playback attempt. During cancellation tests, stop within a delay, a replay
trace, text entry, a held key, and a held mouse-button drag.

Release acceptance requires a responsive UI throughout, no input after the
stop acknowledgement, no stuck input state, explicit errors for unavailable
backends and screens, and byte-stable `.lac.json` round trips after reloading.
