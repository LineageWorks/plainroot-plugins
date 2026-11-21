# plainroot-plugins

This Meson project builds and installs the existing
`plainroot-audio-visualizer-overlay` executable and
`plainroot-audio-visualizer.service` user unit. The overlay reads visualizer
preferences from Settingsd, captures the selected PipeWire source, and draws
the bundled Canvas Lua view on a transparent, click-through surface.

The overlay uses the private built-in visualizer and C adapter described in
[Legacy visualizer plugin ABI](docs/plugin-abi.md). The Lua package host,
desktop editing, and panel integration are tracked in the
[plainroot-plugins proposal](../plainroot-docs/plainroot-desktop-widgets-proposal.md).

Build and stage this project through the desktop workspace:

```sh
just build
just stage
```

In a development Wayland session with Settingsd running:

```sh
just run-ctl visualizer set enabled on
just run-visualizer-overlay --debug
```

For an installed session, start the existing user unit with
`systemctl --user start plainroot-audio-visualizer.service`. Use
`plainroot-ctl visualizer get`, `set`, and `sources` to manage preferences.
The enabled preference controls whether a running service draws an overlay.

The existing loader and Canvas tests run with
`meson test -C build/plainroot-plugins --print-errorlogs` from the desktop
workspace. For live verification, use an isolated Wayland and Settingsd
session. Change the source, view, and output through the CLI, toggle the
overlay, and restart it. Check pointer pass-through, audio recovery, and
wallpaper continuity during the overlay restart.

Licensed under GPL-3.0-or-later. See [LICENSE](LICENSE).
