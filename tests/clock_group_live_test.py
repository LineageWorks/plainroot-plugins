"""Exercise Clock package isolation, instance lifetime, and output changes."""

import json
import os
from pathlib import Path
import signal
import subprocess
import sys
import time

from widget_performance_live import hypr, process_info, running, seed_weather, source, wait_for
from output_lifecycle import monitors


def call(method, *arguments, check=True):
    return subprocess.run(["gdbus", "call", "--session", "--dest", "org.plainroot.Plugins",
                           "--object-path", "/org/plainroot/Plugins", "--method",
                           f"org.plainroot.Plugins1.{method}", *arguments],
                          capture_output=True, check=check, text=True).stdout.strip()


def layers(output):
    groups = json.loads(hypr("-j", "layers")).get(output, {}).get("levels", {})
    return {item["namespace"]: item for item in groups.get("1", [])}


def main():
    if len(sys.argv) != 2:
        raise SystemExit("Usage: clock_group_live_test.py WORKSPACE_BUILD")
    runtime = os.environ.get("XDG_RUNTIME_DIR")
    if not runtime or runtime != os.environ.get("PLAINROOT_DEBUG_SESSION_RUNTIME_DIR"):
        raise SystemExit("Run the Clock test inside an isolated PlainrootDE debug session.")
    build = Path(sys.argv[1]).resolve()
    output = next(iter(monitors()))
    secondary = "plainroot-clock-test"
    assert secondary not in monitors()
    config = Path(runtime) / "clock-group-live.json"
    clock, weather, _ = json.loads((source / "config/desktop.json").read_text())["widgets"]
    second_clock = {**clock, "id": "clock-2", "output": secondary}
    config.write_text(json.dumps({"version": 1, "widgets": [clock, second_clock, weather]}))
    seed_weather(Path(os.environ["XDG_CACHE_HOME"]))
    primary_view = "org.plainroot.Plugins.clock"
    secondary_view = "org.plainroot.Plugins.clock-2"
    weather_view = "org.plainroot.Plugins.weather"
    patch_view = "org.plainroot.Plugins.clock-3"
    editor_view = "org.plainroot.Plugins.edit-mode"

    def instance(name, monitor=output):
        return layers(monitor).get(name)

    def wait_view(name, monitor=output):
        return wait_for(lambda: instance(name, monitor), f"{name} did not map on {monitor}")

    def click(layer):
        width, height = (monitors()[output][name] for name in ("width", "height"))
        pointer = build / "plainroot-editor/plainroot-editor-virtual-pointer"
        subprocess.run([pointer, str(layer["x"] + layer["w"] // 2),
                        str(layer["y"] + layer["h"] // 2), str(width), str(height)], check=True)

    def delete():
        keyboard = build / "plainroot-panel/plainroot-panel-virtual-keyboard"
        subprocess.run([keyboard, "delete"], check=True)

    with running([build / "plainroot-plugins/plainroot-pluginsd", "--run", "--config", config]) as host:
        try:
            wait_for(lambda: call("GetWidgetsEnabled", check=False) == "(true,)", "widget host did not start")
            clock_pid = wait_view(primary_view)["pid"]
            wait_view(weather_view)
            for _ in range(2):
                assert hypr("output", "create", "headless", secondary).strip() == "ok"
                assert wait_view(secondary_view, secondary)["pid"] == clock_pid
                assert instance(primary_view)["pid"] == clock_pid
                assert hypr("output", "remove", secondary).strip() == "ok"
                wait_for(lambda: secondary not in monitors(), "second output did not retire")
                assert wait_view(primary_view)["pid"] == clock_pid
            wait_view(weather_view)
            settled = []
            for _ in range(5):
                call("AddWidget", "1", output)
                added = wait_view(patch_view)
                assert added["pid"] == clock_pid
                wait_for(lambda: list(layers(output))[-1:] == [editor_view],
                         "editor did not stay above the new Clock")
                click(added)
                delete()
                wait_for(lambda: not instance(patch_view), "removed Clock still exists")
                assert instance(primary_view)["pid"] == clock_pid
                call("SetEditMode", "false")
                wait_for(lambda: not instance(editor_view), "editor did not close")
                time.sleep(0.25)
                sample = process_info(clock_pid)
                settled.append((sample["memory_kib"]["Pss"], sample["open_fds"]))
            # Ignore the first cycle, which warms driver allocations.
            assert max(fds for _, fds in settled[1:]) <= settled[1][1] + 2, settled
            print("Settled Clock PSS KiB and descriptors", settled, flush=True)
            weather_pid = wait_view(weather_view)["pid"]
            os.kill(clock_pid, signal.SIGKILL)
            wait_for(lambda: (widget := instance(primary_view)) and widget["pid"] != clock_pid,
                     "host did not restart the failed Clock package")
            assert instance(weather_view)["pid"] == weather_pid, "Clock crash restarted Weather"
            live_pids = [instance(primary_view)["pid"], weather_pid]
            call("SetWidgetsEnabled", "false")
            wait_for(lambda: not layers(output), "disable did not retire widget surfaces")
            wait_for(lambda: all(not Path(f"/proc/{pid}").exists() for pid in live_pids),
                     "disabled widget workers were not reaped")
            call("SetWidgetsEnabled", "true")
            wait_view(primary_view)
            wait_view(weather_view)
            assert host.poll() is None
        finally:
            if secondary in monitors():
                hypr("output", "remove", secondary)
    print("Clock group add/remove, output hotplug, crash isolation, and disable passed.", flush=True)


if __name__ == "__main__":
    main()
