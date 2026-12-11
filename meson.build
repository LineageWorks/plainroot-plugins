project(
  'plainroot-plugins',
  ['c', 'cpp'],
  version: '0.1.3',
  license: 'GPL-3.0-or-later',
  license_files: ['LICENSE', 'LICENSE-Material-Icons-Apache-2.0'],
  meson_version: '>= 1.3.0',
  default_options: [
    'warning_level=3',
    'c_std=c11',
    'cpp_std=c++23',
  ],
)

cc = meson.get_compiler('cpp')
dl_dep = cc.find_library('dl', required: false)

wayland_dep = dependency('wayland-client', version: '>= 1.22')
wayland_adapter_dep = dependency('plainroot-wayland')
vulkan_dep = dependency('vulkan', version: '>= 1.2')
audio_dep = dependency('plainroot-audio', version: '>= 0.1.2')
render_dep = dependency('plainroot-render', version: '>= 0.1.0')
gfx_vulkan_dep = dependency('plainroot-gfx-vulkan', version: '>= 0.1.0')
settings_client_dep = dependency('plainroot-settings-client', version: '>= 0.1.0')
audio_visualizer_dep = dependency('plainroot-audio-visualizer', version: '>= 0.3.0')
canvas_lua_dep = dependency('plainroot-canvas-lua', version: '>= 0.2.0')
glib_dep = dependency('glib-2.0')
gio_dep = dependency('gio-2.0')
core_dep = dependency('plainroot-core', version: '>= 0.3.0')
ui_dep = dependency('plainroot-ui', version: '>= 0.28.0')
config_dep = dependency('plainroot-config', version: '>= 0.2.1')
i18n_dep = dependency('plainroot-i18n', version: '>= 0.1.0')
toolkit_dep = dependency('plainroot-toolkit', version: '>= 0.32.0')
toolkit_lua_dep = dependency('plainroot-toolkit-lua')
toolkit_canvas_dep = dependency('plainroot-toolkit-lua-canvas')
image_dep = dependency('plainroot-image')
icu_deps = [dependency('icu-i18n'), dependency('icu-uc')]
net_dep = dependency('plainroot-net')
lua_dep = dependency(
  'lua5.5', 'lua55', 'lua-5.5', 'lua', 'lua5.4', 'lua54', 'lua-5.4',
  version: ['>= 5.4', '< 5.6'],
  method: 'pkg-config',
)
json_dep = dependency('jansson')
sqlite_dep = dependency('sqlite3')
threads_dep = dependency('threads')
systemd_dep = dependency('libsystemd')

plugins_client = library(
  'plainroot-plugins-client', 'src/edit_client.c',
  include_directories: include_directories('include'),
  dependencies: systemd_dep,
  gnu_symbol_visibility: 'hidden',
  version: meson.project_version(), soversion: '0',
  install: true,
)
install_headers('include/plainroot/plugins/client.h', subdir: 'plainroot/plugins')
pkg = import('pkgconfig')
pkg.generate(plugins_client, description: 'Plainroot desktop widget host client')

media_dependencies = [gio_dep, core_dep, image_dep, dependency('libcurl', version: '>= 7.85')]
media_lib = static_library(
  'plainroot-plugins-media', ['src/media/media_provider.cpp', 'src/media/media_artwork.cpp'],
  include_directories: include_directories('include'),
  dependencies: media_dependencies,
  install: true,
)
pkg.generate(media_lib, description: 'Plainroot internal media widget support',
             requires: media_dependencies)
install_headers('include/plainroot/plugins/detail/media_provider.hpp',
                'include/plainroot/plugins/detail/media_artwork.hpp',
                subdir: 'plainroot/plugins/detail')
media_dep = declare_dependency(link_with: media_lib,
  include_directories: include_directories('include'), dependencies: media_dependencies)

plugin_data_dir = get_option('datadir') / 'plainroot-plugins'
desktop_support = static_library(
  'plainroot-plugin-desktop-support',
  ['src/desktop/config.cpp', 'src/desktop/service.cpp', 'src/desktop/editor_geometry.cpp'],
  include_directories: include_directories('include'),
  cpp_args: [
    '-DPLAINROOT_PLUGIN_INSTALL_DIR="' + (get_option('prefix') / plugin_data_dir) + '"',
    '-DPLAINROOT_PLUGIN_DATA_DIR="' + plugin_data_dir + '"',
    '-DPLAINROOT_PLUGIN_SOURCE_DIR="' + meson.current_source_dir() + '"',
  ],
  dependencies: [config_dep, core_dep, json_dep, lua_dep],
)
desktop_dep = declare_dependency(
  link_with: desktop_support,
  include_directories: include_directories('include'),
  dependencies: [config_dep, core_dep, json_dep, lua_dep],
)

installed_visualizer_views = get_option('prefix') / get_option('datadir') / 'plainroot-audio-visualizer/views'
visualizer_source = audio_visualizer_dep.get_variable(pkgconfig: 'srcdir', default_value: '')
visualizer_views = installed_visualizer_views
visualizer_view_args = ['-DPLAINROOT_AUDIO_VISUALIZER_VIEWS_DIR="' + installed_visualizer_views + '"']
if visualizer_source != ''
  visualizer_views = visualizer_source / 'views'
  visualizer_view_args += ['-DPLAINROOT_AUDIO_VISUALIZER_VIEWS_SOURCE_DIR="' + visualizer_views + '"']
endif

desktop_host = executable(
  'plainroot-pluginsd',
  ['src/desktop/main.cpp', 'src/desktop/widget.cpp', 'src/desktop/weather_art.cpp', 'src/desktop/clock_art.cpp', 'src/desktop/widget_texture.cpp', 'src/desktop/weather.cpp',
   'src/desktop/geocoding.cpp', 'src/desktop/weather_service.cpp',
   'src/desktop/editor.cpp', 'src/desktop/settings_dialog.cpp', 'src/desktop/edit_session.cpp',
   'src/desktop/hyprland_edit_workspace.cpp', 'src/desktop/daemon_control.cpp',
   'src/desktop/player.cpp', 'src/audio/pipewire_capture.cpp', 'src/plugins/sound_visualizer.c'],
  c_args: visualizer_view_args,
  link_with: plugins_client,
  dependencies: [desktop_dep, media_dep, audio_visualizer_dep, core_dep, i18n_dep, toolkit_dep, toolkit_lua_dep, toolkit_canvas_dep, net_dep,
                 canvas_lua_dep, ui_dep, image_dep, icu_deps, glib_dep, gio_dep, sqlite_dep, threads_dep,
                 render_dep, wayland_adapter_dep, systemd_dep, audio_dep],
  install: true,
)
test('preconfigured desktop widgets', desktop_host,
     args: ['--config', files('config/desktop.json'), '--check'])
test('Player responsive desktop layout', desktop_host,
     args: ['--config', files('packages/player/desktop.json'), '--check'])
test('Independently installed Lua widget packages', find_program('python3'),
     args: [files('tests/external_package_test.py'), desktop_host])

placement_tests = executable('plainroot-widget-placement-tests', 'tests/placement_test.cpp',
                             dependencies: desktop_dep,
  build_by_default: get_option('build_tests'))
test('Desktop widget placement and legacy migration', placement_tests,
     args: files('config/desktop.json'))

weather_service_tests = executable(
  'plainroot-widget-weather-service-tests',
  ['tests/weather_service_test.cpp', 'src/desktop/geocoding.cpp', 'src/desktop/weather.cpp',
   'src/desktop/weather_service.cpp'],
  include_directories: include_directories('src'),
  dependencies: [desktop_dep, i18n_dep, icu_deps, glib_dep, net_dep, sqlite_dep, threads_dep],
  build_by_default: get_option('build_tests'),
)
test('Weather forecast sharing, cancellation, and cache limits', find_program('python3'),
     args: [files('tests/weather_service_fixture.py'), weather_service_tests])

install_subdir('packages', install_dir: plugin_data_dir,
               exclude_files: ['clock/theme-generator.json'])
install_data('packages/clock/theme-generator.json', rename: 'generator.json',
             install_dir: get_option('datadir') / 'plainroot/appearance/generators/org.plainroot.clock')
install_data('config/org.plainroot.Weather.desktop', install_dir: get_option('datadir') / 'applications')
hicolor = get_option('datadir') / 'icons/hicolor/scalable'
install_data('packages/weather/icons/plainroot-weather.svg', 'icons/plainroot-weather-symbolic.svg', install_dir: hicolor / 'apps')
foreach condition : ['clear', 'clear-night', 'few-clouds', 'few-clouds-night', 'fog', 'overcast',
                     'light-rain', 'heavy-rain', 'freezing-rain', 'showers', 'showers-scattered', 'sleet', 'snow', 'storm', 'windy']
  filename = 'weather-' + condition + '.svg'
  install_data('packages/weather/icons' / filename, rename: 'plainroot-' + filename, install_dir: hicolor / 'status')
endforeach
install_data('config/desktop.json', 'LICENSE-Material-Icons-Apache-2.0', install_dir: plugin_data_dir)
subdir('po')

wayland_scanner = find_program('wayland-scanner')
wayland_protocols_dep = dependency('wayland-protocols', version: '>= 1.31')
xdg_shell_xml = files(
  wayland_protocols_dep.get_variable('pkgdatadir') / 'stable/xdg-shell/xdg-shell.xml',
)
layer_shell_xml = files('protocols/wlr-layer-shell-unstable-v1.xml')
xdg_shell_code = custom_target(
  'xdg-shell-private-code',
  input: xdg_shell_xml,
  output: 'xdg-shell-protocol.c',
  command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
)
layer_shell_header = custom_target(
  'layer-shell-client-header',
  input: layer_shell_xml,
  output: 'wlr-layer-shell-unstable-v1-client-protocol.h',
  command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'],
)
layer_shell_code = custom_target(
  'layer-shell-private-code',
  input: layer_shell_xml,
  output: 'wlr-layer-shell-unstable-v1-protocol.c',
  command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
)

example_plugin = shared_module(
  'plainroot-example-plugin',
  'examples/example_plugin.c',
  include_directories: include_directories('src'),
  install: false,
  build_by_default: get_option('build_tests'),
)

sound_visualizer_plugin = shared_module(
  'plainroot-sound-visualizer',
  'src/plugins/sound_visualizer.c',
  include_directories: include_directories('src'),
  c_args: visualizer_view_args,
  dependencies: [audio_dep, audio_visualizer_dep, canvas_lua_dep, render_dep,
                 core_dep],
  install: false,
  build_by_default: get_option('build_tests'),
)

visualizer_overlay = executable(
  'plainroot-audio-visualizer-overlay',
  [
    'src/visualizer_overlay_main.cpp',
    'src/audio/pipewire_capture.cpp',
    'src/audio/visualizer_process_lock.cpp',
    'src/graphics/vulkan_renderer.cpp',
    'src/plugins/canvas_theme.cpp',
    'src/plugins/plugin_loader.cpp',
    'src/plugins/sound_visualizer.c',
    'src/plugins/wayland_plugin_host.cpp',
    'src/wayland/overlay_event_wait.cpp',
    'src/wayland/wayland_outputs.cpp',
    'src/wayland/overlay_surfaces.cpp',
    xdg_shell_code,
    layer_shell_header,
    layer_shell_code,
  ],
  include_directories: include_directories('src'),
  c_args: visualizer_view_args,
  dependencies: [wayland_dep, vulkan_dep, audio_dep, render_dep,
                 gfx_vulkan_dep, settings_client_dep, audio_visualizer_dep,
                 canvas_lua_dep, core_dep, ui_dep, glib_dep, dl_dep, desktop_dep],
  install: true,
)

visualizer_service_config = configuration_data()
visualizer_service_config.set('BINDIR', get_option('prefix') / get_option('bindir'))
configure_file(
  input: 'systemd/plainroot-audio-visualizer.service.in',
  output: 'plainroot-audio-visualizer.service',
  configuration: visualizer_service_config,
  install: true,
  install_dir: get_option('datadir') / 'systemd' / 'user',
)

plugin_loader_tests = executable(
  'plainroot-plugins-plugin-loader-tests',
  ['tests/plugin_loader_test.cpp', 'src/plugins/plugin_loader.cpp'],
  dependencies: [audio_dep, dl_dep, render_dep],
  build_by_default: get_option('build_tests'),
)

test('plugin loader', plugin_loader_tests, args: [example_plugin])
test('sound visualizer plugin loader', plugin_loader_tests,
     args: [sound_visualizer_plugin, 'sound-visualizer'])
test('sound visualizer legacy host palette', plugin_loader_tests,
     args: [sound_visualizer_plugin, 'sound-visualizer',
            '--legacy-host'])
test('sound visualizer partial accent override', plugin_loader_tests,
     args: [sound_visualizer_plugin, 'sound-visualizer',
            '--accent-red-override'])
test('sound visualizer waveform view', plugin_loader_tests,
     args: [sound_visualizer_plugin, 'sound-visualizer',
            visualizer_views / 'wave.lua'])
test('sound visualizer wave-line view', plugin_loader_tests,
     args: [sound_visualizer_plugin, 'sound-visualizer',
            visualizer_views / 'wave_line.lua'])
test('sound visualizer spectrum waves view', plugin_loader_tests,
     args: [sound_visualizer_plugin, 'sound-visualizer',
            visualizer_views / 'spectrum_waves.lua'])

canvas_theme_tests = executable(
  'plainroot-plugins-canvas-theme-tests',
  ['tests/canvas_theme_test.cpp', 'src/plugins/canvas_theme.cpp'],
  dependencies: [core_dep, ui_dep],
  build_by_default: get_option('build_tests'),
)
test('Canvas theme snapshot integration', canvas_theme_tests)
