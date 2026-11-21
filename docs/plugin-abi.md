# Legacy visualizer plugin ABI

The C-compatible v1 interface in `src/plugins/plugin_api.h` remains internal
to the standalone visualizer overlay and its tests. The header is uninstalled.
The overlay constructs the built-in visualizer directly from its descriptor.
The wallpaper daemon's Lua plugin host has been retired. The original host
and its configuration and reload behavior are recorded below for reference.

## Ownership

A plugin owns its feature and its views. A host loads one plugin module and
receives the plugin id and name, view descriptors, and instance lifecycle
callbacks from the same entry point. ABI v1 has no configuration-schema or
settings-introspection callback. The host does not load one module and then
search for a separate view module.

Each view has a plugin-local id, layer-shell surface options, and create,
destroy, update, and render callbacks. The host owns compositor connections
and scheduling; the plugin owns view state and feature-specific behavior.
The `PLAINROOT_PLUGIN_VIEW_REQUIRES_AUDIO` capability tells the host that this
view requires live waveform and spectrum snapshots. Wallpaperd also enables
capture when any configured wallpaper is audio-reactive.

View descriptors declare default layer-shell options: background, bottom, top,
or overlay layer; top/right/bottom/left anchors; exclusive zone; and keyboard
interactivity, requested width, and requested height. A zero dimension asks
the compositor to determine that dimension from the corresponding pair of
anchors. A view receives an opaque surface handle through the host when it
requests a surface for an output. The handle cannot be used to access private
Wayland objects directly.

Configured plugin surfaces are registered as independent Vulkan presentation
targets. Render commands may target every output, one output by global ID, or a
specific plugin surface through its opaque surface handle. The renderer keeps
surface ownership and presentation separate from plugin command generation.

## Boundary rules

- The ABI is C-compatible and uses fixed-width integer types.
- The plugin descriptor carries the ABI version and structure size. Other
  extensible records carry a structure size so the host can check the fields
  it reads.
- Strings and arrays are borrowed for the duration of the callback unless an
  explicit copy function is provided.
- The host allocates host-owned objects; plugins release only objects returned
  through plugin-owned destroy functions.
- Plugin callbacks must not block the Wayland dispatch thread.
- Audio snapshots use the typed frame structure; plugin settings use the
  configuration callback's string key/value array.
- The host exposes logging, output queries, plugin-surface creation and
  destruction, and an optional Canvas theme callback. Output `width` and
  `height` are logical surface coordinates after applying the output transform
  and integer scale; `scale` reports the output's integer scale factor. Plugins
  should use these dimensions for layout so their commands match the configured
  layer surface. Plugin callbacks return success or failure; the loader reports
  a plugin-specific error when preparation or rendering fails.

The append-only `get_canvas_theme` host callback is optional and must only be
read when `struct_size` includes that field. It copies a Canvas palette into a
caller-sized record with nine RGBA roles in this order: canvas, surface,
surface variant, primary text, secondary text, accent, on-accent, focus, and
danger. The dark flag describes the palette; the high-contrast flag is
reserved for a host that can provide such a palette and is not currently set
by wallpaperd. The callback returns zero when no selected appearance snapshot
is available. It does not expose the settings protocol or grant plugins
access to theme files. Wallpaperd loads and validates the selected bundle,
then owns palette updates during the plugin lifetime. A plugin's configured
accent channels override the corresponding theme channels; omitted channels
keep their semantic theme values.

## Module entry point

ABI v1 exposes one query symbol:

```c
const plainroot_plugin_descriptor_v1 *plainroot_plugin_query_v1(void);
```

The descriptor contains the plugin id and name, view descriptors, and callbacks
for instance creation, optional configuration, and destruction. ABI v1 accepts
one ABI version; the descriptor has no supported-version list. Configuration
is passed as an array of string key/value pairs, and the loader checks keys are
1–256 bytes and values are no longer than 4096 bytes. Each view
descriptor includes create, destroy, update, and render callbacks.
The descriptor is immutable after the query call. A later ABI version gets a
new symbol or an explicit versioned query function; existing hosts must not
reinterpret a newer structure.

## Lifecycle

The host lifecycle is:

1. Load the module and validate its descriptor and view descriptors.
2. Create the plugin instance and pass its configured key/value settings to
   the optional configure callback. The plugin validates its own settings.
3. Create each declared view. Each view receives its plugin id, view id, host
   context, and surface options.
4. The host context allows output queries and plugin-owned surface creation.
   Frames always contain a timestamp; audio fields are populated when capture
   is enabled and are empty or zero otherwise.
5. Render callbacks emit commands into a host-owned command list.
6. Destroy views and the plugin instance before unloading the module.

When output or plugin-surface lifecycle changes, wallpaperd retires the
renderer, destroys plugin views and their surfaces, synchronizes Wayland
surfaces, and prepares new views against the current output metadata. Views
must release their opaque surface handles in their destroy callback. A view
targeting an output that is temporarily unavailable may remain dormant until
wallpaperd recreates it after an output change.

Plugin loading, configuration, view creation, and renderer preparation must all
succeed before a configuration takes effect. For reloads, wallpaperd retires
the current renderer and plugin runtime before preparing replacements because
the Wayland FIFO protocol permits one active FIFO per surface. If preparation
fails, it attempts to recreate the previous runtime; the daemon exits if that
restoration fails. This is best-effort runtime restoration, not uninterrupted
presentation during reload.

## View model

Views are descriptors plus instance state, not independent modules. A
descriptor declares stable identity and layer-shell options; the instance
receives the host surface/context when created. The current implementation
uses this model for wallpaperd plugins.

The host context exposes output metadata through indexed query callbacks. It
does not expose Vulkan or private Wayland structs. Surface creation returns an
opaque handle, and render services use typed command structures. ABI v1 does
not provide general scene or settings callbacks; the Canvas palette callback
is a narrow, optional semantic snapshot.

On each scheduled frame, the host sends a timestamp to every view. When audio
capture is enabled, it also sends the normalized audio level and borrowed
waveform and Cava spectrum snapshots. Both data pointers remain valid through
the update/render cycle. Their sample or bin counts and the spectrum channel
count are supplied in the frame structure. The view receives an update callback
followed by a render callback. Rendering failure aborts the frame with a
plugin-specific error; plugin code does not control the host's Wayland dispatch
or frame pacing. The built-in sound visualizer declares the audio capability;
its analyzer settings are read only from that plugin's settings table.

Render callbacks emit backend-neutral commands into a host-owned command list.
ABI v1 supports `clear_color`, `rectangle`, `ellipse`, `polyline`, `text`, and
the batched `spectrum_bars` command. Plugins do not receive Vulkan handles or
command buffers. The Vulkan bridge consumes `clear_color` for target
backgrounds, shape commands for pixel-space geometry, `text` for UTF-8 text,
and `spectrum_bars` for bounded Cava bins with renderer-side bar geometry.
Polyline points are passed as six-value `x, y, r, g, b, a` tuples. Text uses
bottom-origin output pixel space: `x` is the left edge and `y` is the glyph
baseline. Text is shaped with HarfBuzz and rasterized with FreeType into a
persistent glyph cache. Font selection and fallback are host-managed through
the root-level configuration `fonts` array. Commands target an output global
ID or an opaque surface handle. After the target background is established,
drawable commands execute in emission order, so later commands appear above
earlier ones. `clear_color` establishes the target background and is not a
draw-order primitive. An output ID of `0` with no surface handle means all
outputs, while a nonzero ID limits the command to one output. A surface handle
takes precedence over output targeting. ABI v1 has no image command; a later
ABI revision may add one. The built-in sound visualizer demonstrates the
spectrum-bars path and keeps its view in the same plugin module as its
lifecycle and configuration.

Rectangle and text commands may include an optional pixel-space clip rectangle.
The host intersects it with the output bounds and applies it only to that
primitive. A clip with a non-positive width or height is rejected. The clip
fields are an additive extension to the command structure; older plugins that
report the original structure size continue to render without clipping.

## Configuration

Wallpaperd uses `plainroot-config` to load and validate the host's Lua
configuration. Plugin settings are passed to each plugin's configure callback
as scalar string key/value pairs. The plugin validates its own keys and values;
ABI v1 does not expose schema or typed-decode callbacks. Plugins do not own
configuration file watching or reload signal handling.

## Compatibility and safety

The loader rejects duplicate plugin ids, unsupported ABI versions, malformed
descriptors, missing required callbacks, and duplicate view ids within a
plugin. A plugin preparation or render failure is reported to wallpaperd; a
configured plugin failure aborts startup or the reload candidate rather than
being silently ignored. On reload, wallpaperd attempts to restore the prior
runtime as described above.
