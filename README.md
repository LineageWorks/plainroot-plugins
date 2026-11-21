# plainroot-plugins

`plainroot-plugins` launches the bundled Clock, Weather, and Sound Visualizer
widgets in a Wayland session with layer-shell support. Each package registers
its Lua service and widget in `plugin.lua`. The host supervises a separate
worker for each configured widget instance.

## Desktop preset

| Widget | Position (x, y) | Size | Settings |
| --- | --- | --- | --- |
| Clock | 24, 24 | 204 × 100 | Local time in 24-hour format |
| Weather | 24, 140 | 296 × 280 | Current conditions and a two-day forecast for Nazareth, Israel |
| Sound Visualizer | 24, 444 | 342 × 104 | 24 bars from the selected PipeWire source, or the default output monitor |

Positions are measured in logical pixels from the top left of the selected
output. The preset uses the leftmost output by default. Weather uses
`32.70087, 35.29719` from the Open-Meteo geocoding result for Nazareth,
Israel (`IL`, GeoNames ID `294098`). The forecast follows the city's timezone
and the widget can display the last successful forecast from its local cache.
[Open-Meteo geocoding result](https://geocoding-api.open-meteo.com/v1/search?name=nazareth&count=10&language=en&format=json) ·
[Forecast API](https://open-meteo.com/en/docs)

From the desktop workspace, run `just run-plugins` or
`just run-staged plainroot-plugins`. To try the layout inside an isolated
session, run the following after building the workspace.

```sh
just debug-session --laptop -- ./build/plainroot-plugins/plainroot-plugins
```

Copy [the preset](config/desktop.json) to
`${XDG_CONFIG_HOME:-$HOME/.config}/plainroot/plugins/desktop.json` to change
placement or settings. `--config FILE` selects a different file and `--check`
validates it without connecting to Wayland or requesting a forecast. Restart
the host after editing its configuration.

## Standalone sound visualizer

This project also installs `plainroot-audio-visualizer-overlay` and
`plainroot-audio-visualizer.service`. The standalone overlay reads its
preferences from Settingsd and uses the same PipeWire and Canvas Lua renderer.
Run one visualizer at a time per Wayland session.

The overlay uses the private built-in visualizer and C adapter described in
[Legacy visualizer plugin ABI](docs/plugin-abi.md). Desktop editing and panel
integration are tracked in the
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
