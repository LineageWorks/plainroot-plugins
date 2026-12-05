"""Exercise the widget settings forms and rendering workers in a private compositor."""

import json
import os
from pathlib import Path
import subprocess
import sys
import time

source = Path(__file__).resolve().parents[1]
workspace = source.parent
sys.path.insert(0, str(workspace / "plainroot-panel/tests"))
from hyprland_live_test import hypr, screenshot, wait_for


def main():
    if len(sys.argv) not in (2, 3):
        raise SystemExit("Usage: widget_settings_live_test.py WORKSPACE_BUILD [LOCALE]")
    runtime = os.environ.get("XDG_RUNTIME_DIR")
    if not runtime or runtime != os.environ.get("PLAINROOT_DEBUG_SESSION_RUNTIME_DIR"):
        raise SystemExit("Run this probe inside an isolated PlainrootDE debug session.")
    build = Path(sys.argv[1]).resolve()
    locale = sys.argv[2] if len(sys.argv) == 3 else "en"
    rtl = locale in ("ar", "he")
    output = json.loads(hypr("-j", "monitors"))[0]["name"]
    width, height = screenshot(output).size
    config = Path(runtime) / "widget-settings-fixture.json"
    preset = json.loads((source / "config/desktop.json").read_text())
    placements = ((12, 52, 220, 108), (12, 172, 310, 250), (12, 440, 310, 108))
    if height < 550:
        placements = ((12, 52, 220, 108), (270, 52, 300, 252), (12, 200, 220, 108))
    for widget, (x, y, w, h) in zip(preset["widgets"], placements):
        widget.pop("bounds_percent")
        widget["bounds"] = dict(x=x, y=y, width=w, height=h)
    config.write_text(json.dumps(preset))
    plugins = build / "plainroot-plugins"
    # The forms can be tested with Weather's offline state.
    proxy = "http://127.0.0.1:9"
    env = {**os.environ, "https_proxy": proxy, "HTTPS_PROXY": proxy, "NO_PROXY": "", "no_proxy": ""}

    def call(method, *args, check=True):
        return subprocess.run(["gdbus", "call", "--session", "--dest", "org.plainroot.Plugins",
                               "--object-path", "/org/plainroot/Plugins", "--method",
                               f"org.plainroot.Plugins1.{method}", *args],
                              capture_output=True, check=check, text=True).stdout.strip()

    def key(*keys):
        # The virtual keyboard roundtrip acknowledges the compositor. Give the
        # widget host time to process each event before moving focus again.
        for stroke in keys:
            subprocess.run([build / "plainroot-panel/plainroot-panel-virtual-keyboard", stroke], check=True)
            time.sleep(0.06)

    def enter_number(*keys):
        # Let Wayland activate text input on the newly focused field.
        time.sleep(0.2)
        key("ctrl-a", *keys)

    def click(x, y):
        consumers_build = Path(os.environ["PLAINROOT_CONSUMERS_BUILD_ROOT"])
        pointer = consumers_build / "plainroot-editor/plainroot-editor-virtual-pointer"
        subprocess.run([pointer, str(x), str(y), str(width), str(height)], check=True)

    def layers():
        levels = json.loads(hypr("-j", "layers"))[output]["levels"]
        return {item["namespace"]: item for item in levels["1"]}

    def pid(namespace):
        return layers().get(namespace, {}).get("pid")

    def stacked():
        return list(layers())[-1:] == ["org.plainroot.Plugins.edit-mode"]

    def wait_for_reload(namespace, old_pid):
        try:
            wait_for(lambda: pid(namespace) not in (None, old_pid) and stacked(),
                     f"{namespace} did not reload beneath the editor")
        except AssertionError as error:
            raise AssertionError(f"{error}; previous PID {old_pid}, current layers {layers()}") from error

    def settings(index):
        return json.loads(config.read_text())["widgets"][index]["settings"]

    def sample_modal_pixel():
        # The inside edge of the dialog stays clear of text and fields.
        x = width // 2 + min(400, width - 16) // 2 - 4
        return screenshot(output).getpixel((x, height // 2 - 15))

    def open_gear(index):
        box = preset["widgets"][index]["bounds"]
        before = sample_modal_pixel()
        click(box["x"] + (72 if rtl else box["width"] - 72), box["y"] + 24)
        wait_for(lambda: sample_modal_pixel() != before, f"settings {index} did not open by pointer")

    with subprocess.Popen([workspace / "scripts/run-localized.sh", locale, plugins / "po",
                           plugins / "plainroot-pluginsd", "--run", "--config", config], env=env) as daemon:
        try:
            hypr("dismissnotify")
            wait_for(lambda: call("GetWidgetTypes", check=False) == "(uint32 15,)", "daemon did not start")
            clock = "org.plainroot.Plugins.clock"
            weather = "org.plainroot.Plugins.weather"
            visualizer = "bars"
            wait_for(lambda: {clock, weather, visualizer} <= layers().keys(), "workers did not start")
            call("SetEditMode", "true")
            wait_for(stacked, "editor did not open above the workers")
            old_clock = pid(clock)
            clock_box = preset["widgets"][0]["bounds"]
            x, y, w, h = (clock_box[name] for name in ("x", "y", "width", "height"))
            time_area = (x + 6, y + h // 2, x + w - 6, y + h - 6)
            before_time = screenshot(output).crop(time_area).tobytes()
            open_gear(0)
            key("right" if rtl else "left", "tab", "left" if rtl else "right", "tab", "tab")
            enter_number("4", "5")
            key("tab", "tab", "tab", "tab", "enter", "tab", "tab", "enter")
            wait_for(lambda: settings(0) == {"time_format": "12h", "clock_style": "analog",
                                             "background_opacity_percent": 45, "show_seconds": True,
                                             "background": "time-of-day"}, "Clock appearance did not save")
            wait_for(lambda: stacked() and screenshot(output).crop(time_area).tobytes() != before_time,
                     "Clock format did not redraw")
            assert pid(clock) == old_clock, "Clock format change restarted its package worker"

            desktop = sample_modal_pixel()
            click(120, 107)
            key("f2")
            wait_for(lambda: sample_modal_pixel() != desktop, "F2 did not open settings")
            key("left" if rtl else "right", "tab", "tab", "tab", "tab", "tab", "tab", "tab", "tab", "enter")
            wait_for(lambda: sample_modal_pixel() == desktop, "Cancel did not close settings")
            assert settings(0)["time_format"] == "12h"
            assert call("GetEditMode") == "(true,)"

            old_weather = pid(weather)
            open_gear(1)
            modal = sample_modal_pixel()
            enter_number("9", "9")
            key("tab", "tab", "tab", "tab", "tab", "tab", "enter")
            assert settings(1) == preset["widgets"][1]["settings"]
            assert sample_modal_pixel() == modal, "an unmatched search closed the dialog"
            key("escape")
            wait_for(lambda: sample_modal_pixel() == desktop, "weather settings did not close")
            assert pid(weather) == old_weather
            open_gear(1)
            key("tab", "enter", "down", "down", "enter",
                "tab", "enter", "down", "down", "down", "enter",
                "tab", "enter", "down", "enter", "tab", "enter", "down", "enter",
                "tab", "tab", "enter")
            wait_for(lambda: settings(1) == {**preset["widgets"][1]["settings"],
                     "temperature_unit": "fahrenheit", "wind_unit": "m/s", "time_format": "12h", "animation": "economy"},
                     "Weather display units did not save")
            wait_for_reload(weather, old_weather)

            visualizer_background = sample_modal_pixel()
            old_visualizer = pid(visualizer)
            open_gear(2)
            key("enter", "down", "down", "down", "enter",
                "tab", "enter", "down", "enter", "tab")
            enter_number("3", "2")
            key("tab")
            enter_number("2")
            key("tab", "tab")
            enter_number("7")
            key("tab")
            enter_number("4", "5")
            key("tab", "tab", "enter")
            expected = {"bar_count": 32, "view": "spectrum_waves", "gain": 2,
                        "stroke_width": 7, "opacity_percent": 45,
                        "source": {"kind": "default"}}
            wait_for(lambda: settings(2) == expected, "Sound visualizer options did not save")
            wait_for_reload(visualizer, old_visualizer)

            wait_for(lambda: sample_modal_pixel() == visualizer_background, "settings dialog did not close")
            old_visualizer = pid(visualizer)
            key("f2")
            wait_for(lambda: sample_modal_pixel() != visualizer_background, "saved visualizer settings did not reopen")
            key("enter", "up", "enter", "tab", "tab")
            enter_number("delete")
            key("tab", "tab")
            enter_number("delete")
            key("tab")
            enter_number("1", "0", "0")
            key("tab", "tab", "enter")
            expected = {"bar_count": 32, "view": "wave_line", "source": {"kind": "default"}}
            wait_for(lambda: settings(2) == expected, "Wave Line did not save with inherited gain")
            wait_for_reload(visualizer, old_visualizer)
            stored = json.loads(config.read_text())["widgets"]
            assert [w["bounds"] for w in stored] == [w["bounds"] for w in preset["widgets"]]
            assert call("GetEditMode") == "(true,)"
            print(f"{locale} {width}×{height}: all widget settings saved and reloaded with placement intact.")
        finally:
            if daemon.poll() is None:
                daemon.terminate()


if __name__ == "__main__":
    main()
