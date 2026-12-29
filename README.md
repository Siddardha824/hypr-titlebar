# hypr-titlebar

Custom Hyprland C++ plugin built for Arch `extra/hyprland 0.57.2-6` (where `hl.decoration.register` / `hyprtoolkit-lua` are not available).

Merges the functionality of:
- `titlebar.lua` — DMS-themed SSD titlebar (rounded top corners, flat bottom edge, centered Pango title, hover-animated minimize/maximize/restore/close buttons, double-click maximize, drag-to-restore for both SSD and CSD windows)
- `csd-minimize` — exposes `XDG_TOPLEVEL_WM_CAPABILITIES_MINIMIZE` and forwards `stateRequest` minimize requests to `Event::bus()->m_events.window.minimize`

`hypr-edge-tile` is kept separate since it is an independent tiling layout plugin.

## Install / Update via hyprpm

```bash
hyprpm add /home/bsr/Projects/hypr-titlebar
hyprpm enable hypr-titlebar
hyprpm reload -n
```

## Reload theme colors

```bash
hyprctl dispatch hypr-titlebar:reload
```

Theme colors are read from `~/.config/hypr/dms/colors.lua` and `~/.config/gtk-4.0/dank-colors.css` and automatically refresh on Hyprland config reload.
