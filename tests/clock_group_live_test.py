"""Exercise Clock package isolation, instance lifetime, and output changes."""

import json
import os
from pathlib import Path
import signal
import socket
import subprocess
import sys
import time

from widget_performance_live import hypr, process_info, running, seed_weather, source, wait_for
from hyprland_live_test import screenshot
from output_lifecycle import monitors


def call(method, *arguments, check=True):
    return subprocess.run(["gdbus", "call", "--session", "--dest", "org.plainroot.Plugins",
                           "--object-path", "/org/plainroot/Plugins", "--method",
                           f"org.plainroot.Plugins1.{method}", *arguments],
                          capture_output=True, check=check, text=True).stdout.strip()


def layers(output):
    groups = json.loads(hypr("-j", "layers")).get(output, {}).get("levels", {})
    return {item["namespace"]: item for item in groups.get("1", [])}


def check_retirement(binary, config, output, clock):
    sibling = {**clock, "id": "clock-retirement",
               "bounds_percent": {**clock["bounds_percent"], "x": 55}}
    namespace = "org.plainroot.Plugins.clock-retirement"

    def save(widgets):
        pending = config.with_suffix(".new")
        pending.write_text(json.dumps({"version": 1, "widgets": widgets}))
        pending.replace(config)

    save([clock])
    parent, worker = socket.socketpair(socket.AF_UNIX, socket.SOCK_SEQPACKET)
    with parent, worker, running([binary, "--config", config,
                                 "--clock-worker", "--receive-placement"], stdin=worker) as process:
        worker.close()
        parent.settimeout(8)
        assert parent.recv(1) == b"\x01", "initial Clock never presented"
        settled = []
        for _ in range(12):
            save([clock, sibling])
            parent.sendall(os.fsencode(config))
            assert parent.recv(1) == b"\x01", "new Clock never presented"
            save([clock])
            parent.sendall(os.fsencode(config))
            wait_for(lambda: namespace not in layers(output), "retired Clock still exists")
            time.sleep(0.25)
            current = process_info(process.pid)
            settled.append((current["memory_kib"]["Pss_Anon"],
                            current["memory_kib"]["Pss"], current["open_fds"]))
            assert layers(output)["org.plainroot.Plugins.clock"]["pid"] == process.pid
        assert max(fds for _, _, fds in settled[1:]) <= settled[1][2] + 2, settled
        warmed = [anon for anon, _, _ in settled[-3:]]
        assert max(warmed) - min(warmed) <= 8 * 1024, settled
        print("Settled Clock anonymous PSS KiB, total PSS KiB, and descriptors", settled, flush=True)


def main():
    if len(sys.argv) != 2:
        raise SystemExit("Usage: clock_group_live_test.py WORKSPACE_BUILD")
    runtime = os.environ.get("XDG_RUNTIME_DIR")
    if not runtime or runtime != os.environ.get("PLAINROOT_DEBUG_SESSION_RUNTIME_DIR"):
        raise SystemExit("Run the Clock test inside an isolated PlainrootDE debug session.")
    build = Path(sys.argv[1]).resolve()
    output = min(monitors().values(), key=lambda entry: (entry["x"], entry["y"], entry["id"]))["name"]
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

    def click_remove(layer):
        width, height = (monitors()[output][name] for name in ("width", "height"))
        consumers_build = Path(os.environ["PLAINROOT_CONSUMERS_BUILD_ROOT"])
        pointer = consumers_build / "plainroot-editor/plainroot-editor-virtual-pointer"
        subprocess.run([pointer, str(layer["x"] + layer["w"] - 24),
                        str(layer["y"] + 24), str(width), str(height)], check=True)

    def editor_painted(layer):
        if list(layers(output))[-1:] != [editor_view]:
            return False
        # The layer listing can include a surface before its first frame.
        # Wait for the colored editor outline at the left edge of the Clock.
        image = screenshot(output)
        left = layer["x"]
        row = layer["y"] + layer["h"] // 2
        outer = image.getpixel((left + 1, row))
        inner = image.getpixel((left + 7, row))
        return sum(abs(a - b) for a, b in zip(outer, inner)) > 40

    binary = build / "plainroot-plugins/plainroot-pluginsd"
    with running([binary, "--run", "--config", config]) as host:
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
            for _ in range(3):
                call("AddWidget", "1", output)
                added = wait_view(patch_view)
                assert added["pid"] == clock_pid
                wait_for(lambda: editor_painted(added),
                         "editor did not stay above the new Clock")
                time.sleep(0.25)
                wait_for(lambda: editor_painted(added), "editor did not settle after stacking")
                click_remove(added)
                try:
                    wait_for(lambda: not instance(patch_view), "removed Clock still exists")
                except AssertionError as error:
                    current = json.loads(config.read_text())
                    ids = [item["id"] for item in current["widgets"]]
                    raise AssertionError(f"Clock removal stalled with layout {ids} and edit state "
                                         f"{call('GetEditMode')}") from error
                assert instance(primary_view)["pid"] == clock_pid
                call("SetEditMode", "false")
                wait_for(lambda: not instance(editor_view), "editor did not close")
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
    wait_for(lambda: not layers(output), "widget host did not release its surfaces")
    check_retirement(binary, config.with_name("clock-retirement.json"), output, clock)
    print("Clock group add/remove, output hotplug, crash isolation, and disable passed.", flush=True)


if __name__ == "__main__":
    main()
