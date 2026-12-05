# plainroot-plugins

`plainroot-pluginsd` launches the bundled Clock, Weather, Player, and Sound Visualizer
widgets in a Wayland session with layer-shell support. Packages register
widgets in `plugin.lua`. Player uses native media controls. Clock instances share a worker
and timer. The timer wakes each minute, or each second while a visible clock
displays seconds. Weather and the audio visualizer use separate rendering
workers.

## Desktop preset

| Widget | Position (x, y) | Size (width × height) | Settings |
| --- | --- | --- | --- |
| Clock | 1.76%, 3.125% | 14.93% × 13.02% | Local time in 24-hour format |
| Weather | 1.76%, 18.23% | 23.43% × 31.25% | Current conditions and a two-day forecast for Nazareth, Israel |
| Sound Visualizer | 1.76%, 57.81% | 25.04% × 13.54% | 24 bars from the selected PipeWire source, or the default output monitor |

Position and size percentages are relative to the selected output's logical
width and height, measured from its top left. The host applies minimum sizes
to keep the widgets usable on small outputs. The preset uses the leftmost
output by default. Weather uses
`32.70087, 35.29719` from the Open-Meteo geocoding result for Nazareth,
Israel (`IL`, GeoNames ID `294098`). The forecast follows the city's timezone
and the widget can display the last successful forecast from its local cache.
Weather widgets with the same coordinates share one refresh per forecast
interval. The host cancels the request when the last widget using that
forecast leaves and keeps up to 64 saved forecasts.
[Open-Meteo geocoding result](https://geocoding-api.open-meteo.com/v1/search?name=nazareth&count=10&language=en&format=json) ·
[Forecast API](https://open-meteo.com/en/docs)

## Runtime commands

```sh
plainroot-pluginsd --run
plainroot-pluginsd --run --headless
plainroot-pluginsd --status
plainroot-pluginsd --stop
```

`--run` starts the host in the foreground. `--headless` detaches it and
appends logs to `$XDG_RUNTIME_DIR/plainroot-pluginsd.log`. Background runs,
`--status`, and `--stop` use the current session bus. `--status` exits with
status 3 when the host is absent. `--stop` waits for a running host and its
widget workers to shut down. Stop a foreground run without a session bus
with Ctrl+C.

From the workspace, use `just run-pluginsd --run` or
`just run-staged plainroot-pluginsd --run`. To try the layout inside an
isolated session, run the following after building the workspace.

```sh
just debug-session --laptop -- ./build/plainroot-plugins/plainroot-pluginsd --run
```

Copy [the preset](config/desktop.json) to
`${XDG_CONFIG_HOME:-$HOME/.config}/plainroot/plugins/desktop.json` to edit
placement or settings manually. `--config FILE` selects a different file and `--check`
validates it without connecting to Wayland or requesting a forecast. Restart
the host after editing its configuration.

### Independently installed clock widgets

An explicit desktop layout entry can select a package by its reverse-domain
ID. Install the package directory under `plainroot-plugins/packages/` in an
XDG system data directory, or under
`$XDG_DATA_HOME/plainroot/plugins/packages/` for a user install. The user
directory takes precedence, then the configured system data directories in
order, then the host's own package directory. Bundled IDs resolve through
their original host registration.

For an independent package, `plugin.lua` declares API version 1, its package
ID, and `runtime = "clock"`. It registers a Toolkit Lua widget and its
service using package-local filenames. The clock runtime passes hour, minute,
time format, and localized meridiem strings to the service and refreshes
the bindings at each minute boundary. Supply a `time_format` field in the
instance settings and validate the layout with `--check` before running it.

Open **Widget settings** in the panel's system menu to preview the available
desktop widgets. Selecting a preview centers the widget on that display,
saves its percentage-based placement, and starts edit mode with it selected.
You can place multiple Clock and Weather widgets. Selecting Sound visualizer
again moves its existing instance and keeps its settings.

With the widget host running, use `plainroot-ctl widgets on`, `off`, or
`status` to control widget visibility for this session. Turning widgets off
also closes edit mode. Your saved layout is used again when widgets are
turned on.

## Edit widget placement

With the widget host running in the same session:

```sh
plainroot-ctl widgets edit on
plainroot-ctl widgets edit off
plainroot-ctl widgets edit status
```

Use `just run-ctl widgets edit on` from the workspace. Drag inside a widget
to move it or drag its lower-right handle to resize it. After clicking the
editor, Tab and Shift+Tab select widgets, the arrow keys move them, and
Shift+arrow resizes. Click a widget's remove icon or select it and press Delete
to save its removal from the desktop. The widget remains available in the
panel picker. Removing the last widget exits edit mode. Escape cancels an
active drag or exits edit mode. Use the settings icon or select a widget and
press F2 to open its configuration. Clock offers ten analog dials, including Roman and railway faces. Digital
choices include DSEG7 Classic and three illustrated segment styles. Times use
the session locale. A segment style falls back to native text when the locale
uses digits or separators outside its glyph set.
The dial, hands and digital digits recolor when the active desktop theme changes.
Select a background color or leave the field blank to follow the theme. Background
opacity ranges from 0% to 100%. Each clock saves its own settings. The digital
face supports 12- and 24-hour time. Enable **Show seconds** for a stepped
second hand or a digital seconds field. New clocks default to **Follow time of day**
under **Background illustration**. It uses local hours for sunrise (05:00),
daylight (07:00), sunset (18:00), and night (20:00). Choose a fixed landscape or
**None** to use just the background color. [Clock artwork and license](packages/clock/art/CREDITS.md)
In Weather settings, type at least two characters of a city or postal code in
Location, then choose a match and save. Matches come from Open-Meteo’s
[geocoding API](https://open-meteo.com/en/docs/geocoding-api) using GeoNames data.
The selected coordinates appear below the field and drive forecast updates.
The widget saves the place ID to look up its name in the desktop language and
keeps the saved name for offline use. Existing layouts keep their coordinates.

Weather adapts to the widget bounds. At 96×96 it shows the condition icon, temperature, and Open-Meteo attribution. Compact cards add the location and condition. A standard 320×240
card adds today's and tomorrow's forecasts. A wide 480×200 card shows the next
three hourly readings, and a 480×360 card also shows apparent temperature,
humidity and wind. Tall cards stack the forecast. Larger cards show the last
successful refresh in the selected city's time zone; cached readings are marked.
In Arabic and Hebrew the hourly forecast begins on the right. Refreshes run every 15 minutes. Missing measurements display as an em dash.

The **Add Weather Widget** desktop entry places a widget on the default output and opens edit mode.
Weather settings offer temperature, wind speed and time format overrides.
Their defaults follow the session locale. A location search sends the text
entered to Open-Meteo. Weather uses the location selected in the dialog and
does not access device positioning.

The Weather widget includes the Plainroot Art landscapes for ten forecast
conditions in four aspect ratios. The scene follows the selected location's
weather, daylight, sunrise and sunset. Forecast text uses a theme-colored scrim.

In **Weather settings → Weather animation**, choose **On (30 fps)** or
**Economy (15 fps)** to enable the v1.1 draft motion. Clouds drift, rain and
snow move, and fog changes opacity. Motion defaults to **Off**. A reduced-motion
theme shows the static WebP. Clear skies also stay still. The layout stores
this choice under `settings.animation` (`off`, `economy`, or `on`).

The widget package includes its scene textures and [artwork credits](packages/weather/SCENE-CREDITS.md).
Maintainers can regenerate them with `python3 tools/import-weather-art.py /path/to/plainroot-art`
using Pycairo, FFmpeg with libwebp, and rsvg-convert. Meson also installs the app
and symbolic icons as `plainroot-weather` and the condition icons under the
`plainroot-weather-*` names in the hicolor theme.

Sound
visualizer offers Bars, Wave, Wave Line, and Spectrum Waves. Bars supports
1 to 1024 bars and Spectrum Waves uses 2 to 256 frequency bins. Both views
capture 1024 spectrum bins per channel, matching the API demo. The widget can
use the session audio source, the default output, or a detected PipeWire
input or output. Optional gain and accent color override the session values
for the desktop widget. Opacity ranges from 0% (transparent) to 100% (full
theme opacity). Wave Line and Spectrum Waves also offer a stroke width of
1 to 32 logical pixels. Leave it blank to size the line to the widget. Save updates the changed widget and preserves its
placement. Cancel leaves its settings as they were.

Clock layout settings accept `clock_style` (`digital` or `analog`),
`background_color` (`#RRGGBB`), and `background_opacity_percent` (0–100).
Use `dial` for the analog design, `digits` for the digital design, `background`
for the illustration (`time-of-day` for automatic switching), and `show_seconds`
for second ticks. Layouts without a background setting use the background color.
Maintainers can
refresh the bundled SVGs with `python3 tools/import-clock-art.py /path/to/plainroot-art`.
The clock package includes DSEG7 Classic Regular v0.46 and its SIL Open Font
License. [DSEG upstream](https://github.com/keshikan/DSEG/releases/tag/v0.46)

The layout JSON stores the visualizer options in `settings`. A layout with
only `"bar_count": 24` uses Bars and inherits the session source, gain, and
accent color. Optional keys are `view` (`bars`, `wave`, `wave_line`,
`spectrum_waves`), `stroke_width` (1 to 32), `opacity_percent` (an integer
from 0 to 100, default 100), `gain` (0 to 10), `accent_color` (`#RRGGBB`), and
`source`. The source is an object with `kind` set to `default`, `input`,
or `output-monitor`. The latter two also require a PipeWire `node` name.
On Hyprland with Lua IPC, the editor opens an empty special workspace on
the editing display and holds workspace navigation there. Select **Exit Edit**
in the panel to return to the previous workspace. The compositor also
restores it if the widget host exits unexpectedly. On other compositors,
drag or resize widgets in the exposed desktop area below open windows.

Each completed edit saves automatically. The packaged preset creates a user
configuration on the first edit. With `--config FILE`, the host updates that
file. An edit converts that instance's legacy pixel bounds to percentages.

## Player

Choose **Player** in the panel's **Widget settings** to add the Now Playing
widget. It discovers MPRIS players on the session bus and follows a playing
source automatically. At larger sizes, the media-source menu lets you keep
a particular player selected while it is available. Playback, seeking,
volume, shuffle, and repeat controls depend on player capabilities. Live
streams and other items with an unknown duration have no seek bar.
[MPRIS Player interface](https://specifications.freedesktop.org/mpris/latest/Player_Interface.html)

The compact widget keeps the transport controls. Wider layouts add track
details and cover art, and tall layouts can give the cover its own row.
Player settings offer a system background, transparency, and three additional
backgrounds. **Solid** uses the entered hex color or a raised theme surface if
left blank. **Blurred cover** uses softened album art. **Cover accent** tints
the whole background with a color sampled from the cover. Both cover modes use
theme colors when artwork is unavailable. The cover itself shows a neutral
placeholder until artwork loads. [Player artwork credits](packages/player/CREDITS.md)

The optional sound visualizer uses the standalone widget's Bars, Wave, Wave
Line, and Spectrum Waves views. It can sit inline, below the metadata, or
expand into the available space. The widget uses the default output mix
unless you select an audio source in settings. The audio capture is separate
from MPRIS player selection. Use Player settings to adjust density, spectrum
sample count, dimensions, gain, accent, stroke width, and opacity.

## Standalone sound visualizer

This project also installs `plainroot-audio-visualizer-overlay` and
`plainroot-audio-visualizer.service`. The standalone overlay reads its
preferences from Settingsd and uses the same PipeWire and Canvas Lua renderer.
Run one visualizer at a time per Wayland session.

The overlay updates when audio, placement, or appearance changes. It redraws
through a short decay when sound stops, then waits for the next update. To
verify presentation with generated silent and 440 Hz WAV files, run the live
test in an isolated session with PipeWire and WirePlumber available.

```sh
PLAINROOT_DEBUG_SKIP_WALLPAPERD=1 PLAINROOT_DEBUG_EXIT_SESSION_ON_APP_EXIT=1 \
  ./scripts/debug-session.sh --laptop -- \
  python3 -B plainroot-plugins/tests/visualizer_activity_live.py build
```

Append `--measure-seconds 16 --include-preset` for a separate CPU and memory
sample with WAV playback at both bar densities and with the desktop preset.

For the near-fullscreen Wave Line CPU gate, run from the desktop workspace:

```sh
PLAINROOT_DEBUG_SKIP_WALLPAPERD=1 PLAINROOT_DEBUG_EXIT_SESSION_ON_APP_EXIT=1 \
  ./scripts/debug-session.sh --laptop-size 1920x1080 --monitors 2 -- \
  python3 -B plainroot-plugins/tests/visualizer_activity_live.py build \
    --wave-line --measure-seconds 60 --check-cpu --virtual-output
```

The fixture uses the private compositor's 60 Hz virtual output, which keeps
receiving frame callbacks if the debug window is covered. It records separate
silent and active CPU samples and checks that active playback averages at
least 55 presents per second. Omit `--check-cpu` for profiling without
thresholds. The release gates and staged-session comparison are in the
[visualizer CPU acceptance plan](../plainroot-docs/plainroot-audio-visualizer-roadmap.md#cpu-acceptance).

The overlay uses the private built-in visualizer and C adapter described in
[Legacy visualizer plugin ABI](docs/plugin-abi.md). Desktop widget development
is tracked in the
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

## Widget performance checks

Use the desktop debug session after building the workspace. The benchmark
records one-core CPU percentage, PSS, per-thread context switches, output
modes, and mapped layers. Add `--monitors 2` to repeat with a second output.
Run with `--frames` separately to count presents with tracing enabled.

```sh
PLAINROOT_DEBUG_SKIP_WALLPAPERD=1 PLAINROOT_DEBUG_EXIT_SESSION_ON_APP_EXIT=1 \
  ./scripts/debug-session.sh --laptop -- \
  python3 -B plainroot-plugins/tests/widget_performance_live.py build

PLAINROOT_DEBUG_SKIP_WALLPAPERD=1 PLAINROOT_DEBUG_EXIT_SESSION_ON_APP_EXIT=1 \
  ./scripts/debug-session.sh --laptop -- \
  python3 -B plainroot-plugins/tests/clock_group_live_test.py build
```

Licensed under GPL-3.0-or-later. See [LICENSE](LICENSE).
