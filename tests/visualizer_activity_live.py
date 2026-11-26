"""Verify visualizer presentation with generated WAVs and a private PipeWire server."""

from array import array
import argparse
from contextlib import contextmanager
import json
import math
import os
from pathlib import Path
import re
import shutil
import subprocess
import time
import wave

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("build", type=Path)
parser.add_argument("--measure-seconds", type=int, default=0)
parser.add_argument("--include-preset", action="store_true")
parser.add_argument("--wave-line", action="store_true",
                    help="Measure the near-fullscreen Wave Line widget through Pluginsd")
parser.add_argument("--check-cpu", action="store_true",
                    help="Enforce the Wave Line CPU budgets over at least 60 seconds per track")
parser.add_argument("--virtual-output", action="store_true",
                    help="Use the 60 Hz virtual output in a two-output debug session")
args = parser.parse_args()
if not 0 <= args.measure_seconds <= 120:
    parser.error("measurement duration must be between 0 and 120 seconds")
if args.wave_line and (not args.measure_seconds or args.include_preset):
    parser.error("--wave-line requires --measure-seconds and excludes --include-preset")
if args.check_cpu and (not args.wave_line or args.measure_seconds < 60):
    parser.error("--check-cpu requires --wave-line and --measure-seconds of at least 60")
build = args.build.resolve()
runtime_path = os.environ.get("XDG_RUNTIME_DIR")
if not runtime_path or runtime_path != os.environ.get("PLAINROOT_DEBUG_SESSION_RUNTIME_DIR"):
    raise SystemExit("Run the visualizer test inside an isolated PlainrootDE debug session.")
runtime = Path(runtime_path)
source = Path(__file__).resolve().parents[1]
env = {**os.environ, "PIPEWIRE_REMOTE": "pipewire-0", "PIPEWIRE_RUNTIME_DIR": str(runtime)}
env.pop("PIPEWIRE_CONFIG_NAME", None)
primary_sink = "plainroot-benchmark-sink"
secondary_sink = "plainroot-benchmark-secondary"
conf = runtime / "pipewire" / "pipewire.conf.d"
conf.mkdir(parents=True, exist_ok=True)
shutil.copyfile("/usr/share/pipewire/pipewire.conf", conf.parent / "pipewire.conf")
if args.wave_line:
    (conf / "60-wave-line-clock.conf").write_text("""
context.properties = {
  default.clock.rate = 48000
  default.clock.quantum = 512
  default.clock.min-quantum = 512
  default.clock.max-quantum = 512
}
""")
(conf / "70-widget-fixture.conf").write_text("""
context.objects = [
  { factory = adapter
    args = {
      factory.name = support.null-audio-sink
      node.name = plainroot-benchmark-sink
      media.class = Audio/Sink
      priority.session = 1500
      audio.position = [ FL FR ]
    }
  }
  { factory = adapter
    args = {
      factory.name = support.null-audio-sink
      node.name = plainroot-benchmark-secondary
      media.class = Audio/Sink
      priority.session = 500
      audio.position = [ FL FR ]
    }
  }
]
""")
server = {**env, "PIPEWIRE_CONFIG_DIR": str(conf.parent)}
for name, amplitude in [("silent", 0), ("signal", 15000)]:
    with wave.open(str(runtime / f"{name}.wav"), "wb") as audio:
        audio.setparams((2, 2, 48000, 0, "NONE", ""))
        samples = array("h")
        for i in range(4800):
            sample_value = int(amplitude * math.sin(2 * math.pi * 440 * i / 48000))
            samples.extend((sample_value, sample_value))
        data = samples.tobytes()
        audio.writeframes(data * max(150, (args.measure_seconds + 8) * 10))

@contextmanager
def running(args, name, env=env):
    with (runtime / name).open("w") as log:
        process = subprocess.Popen(args, env=env, stdout=log, stderr=log)
        try:
            yield process
        finally:
            if process.poll() is None:
                process.terminate()
                try:
                    process.wait(timeout=5)
                except subprocess.TimeoutExpired:
                    process.kill()
                    process.wait()

def until(test, what, timeout=10):
    start = time.monotonic()
    while time.monotonic() - start < timeout:
        if test():
            return
        time.sleep(0.05)
    for path in runtime.glob("*.log"):
        print(path.name, path.read_text()[-3000:], flush=True)
    raise AssertionError(what)

def dump():
    try:
        return json.loads(subprocess.check_output(["pw-dump"], env=env, timeout=2, stderr=subprocess.DEVNULL))
    except (subprocess.SubprocessError, json.JSONDecodeError):
        return []

def sound_ready():
    names = {node.get("info", {}).get("props", {}).get("node.name") for node in dump()}
    return {primary_sink, secondary_sink} <= names

@contextmanager
def audio_server():
    with running(["pipewire"], "fixture-pipewire.log", server) as pipewire:
        until(sound_ready, "Private PipeWire sink did not appear")
        with running(["wireplumber", "--profile", "policy"], "fixture-wireplumber.log") as wireplumber:
            until(lambda: len(dump()) > 30, "WirePlumber did not connect")
            yield pipewire, wireplumber

desktop_preset = json.loads((source / "config/desktop.json").read_text())
visualizer = desktop_preset["widgets"][-1]
config = runtime / "visualizer.json"
overlay_binary = build / "plainroot-plugins/plainroot-audio-visualizer-overlay"
trace = {**env, "PLAINROOT_PROFILE_RENDER_STAGES": "1"}

def frames(log):
    return (runtime / log).read_text().count("stage=present_call ")

def present_count_since(log, offset):
    with log.open() as stream:
        stream.seek(offset)
        return sum(int(count) for count in re.findall(r"\bpresent_call_n=(\d+)", stream.read()))

def capture_state():
    return [node["info"]["state"] for node in dump()
            if node.get("info", {}).get("props", {}).get("node.name") == "plainroot-audio-capture"]

def play(name, target=primary_sink):
    return running(["pw-play", "--target", target, str(runtime / f"{name}.wav")],
                   "fixture-play.log")


def desktop_test(view):
    log = f"overlay-{view}.log"
    widget = {**visualizer, "settings": {**visualizer["settings"], "view": view}}
    config.write_text(json.dumps({"version": 1, "widgets": [widget]}))
    with running([overlay_binary, "--config", config, "--worker", "visualizer"], log, trace):
        until(lambda: frames(log) > 0, "The disconnected overlay never presented")
        assert_idle(log, f"{view} disconnected")
        with audio_server():
            with play("silent"):
                until(lambda: capture_state() == ["running"], "The private capture never started")
                assert_idle(log, f"{view} silent")
            initial = frames(log)
            with play("signal"):
                responds(log, initial, f"{view} active")
            time.sleep(1)
            assert_idle(log, f"{view} settled")
        time.sleep(1)
        initial = frames(log)
        with audio_server():
            with play("signal"):
                responds(log, initial, f"{view} server recovery")


def desktop_override_test():
    from widget_performance_live import hypr, wait_for
    from hyprland_live_test import screenshot

    settings = {**visualizer["settings"], "view": "wave_line", "gain": 2, "accent_color": "#FF00FF",
                "source": {"kind": "output-monitor", "node": secondary_sink}}
    widget = {**visualizer, "settings": settings}
    del widget["bounds_percent"]
    widget["bounds"] = {"x": 24, "y": 120, "width": 300, "height": 96}
    config.write_text(json.dumps({"version": 1, "widgets": [widget]}))
    output = json.loads(hypr("-j", "monitors"))[0]["name"]
    log = "overlay-override.log"

    def idle_line_visible():
        row = screenshot(output).crop((40, 167, 304, 170))
        return sum(r > 128 and g < 40 and b > 128 for r, g, b in row.getdata()) > 150

    with audio_server(), running([overlay_binary, "--config", config, "--worker", "visualizer"],
                                 log, trace):
        until(lambda: frames(log) > 0, "Configured Wave Line never presented")
        wait_for(idle_line_visible, "Configured Wave Line did not draw its magenta center line")
        with play("signal", secondary_sink):
            until(lambda: any(props.get("node.name") == "plainroot-audio-capture" and
                              props.get("target.object") == secondary_sink
                              for node in dump()
                              if (props := node.get("info", {}).get("props", {}))),
                  "The widget did not capture the configured PipeWire output")
            responds(log, frames(log), "desktop Wave Line override")


def assert_idle(log, label):
    initial = frames(log)
    time.sleep(1)
    current = frames(log)
    print(label, "frames", current - initial, flush=True)
    assert current == initial


def responds(log, initial, label):
    until(lambda: frames(log) > initial + 10, f"The overlay did not respond during {label}")
    print(label, "frames", frames(log) - initial, flush=True)


def standalone_test():
    cli = build / "plainroot-cli/plainroot-ctl"
    log = "standalone.log"

    def setting(*arguments):
        subprocess.run([cli, *arguments], check=True, env=env, stdout=subprocess.DEVNULL)

    outputs = json.loads(subprocess.check_output(["hyprctl", "-j", "monitors"], env=env))
    setting("settings", "set", "default-output", outputs[0]["name"])
    setting("visualizer", "set", "view", "wave_line")
    setting("visualizer", "set", "enabled", "on")
    try:
        with audio_server():
            with running([overlay_binary, "--debug"], log, trace):
                until(lambda: frames(log) > 0, "Standalone visualizer never presented")
                initial = frames(log)
                with play("signal"):
                    responds(log, initial, "standalone wave")
                setting("visualizer", "set", "source", "output-monitor", secondary_sink)
                until(lambda: (runtime / log).read_text().count("phase=create-device ") >= 2,
                      "Standalone visualizer did not load the changed source")
                with play("signal", secondary_sink):
                    until(lambda: capture_state() == ["running"], "Changed source never started")
                    responds(log, frames(log), "standalone source change")
                time.sleep(1)
                assert_idle(log, "standalone settled")
    finally:
        setting("visualizer", "set", "enabled", "off")
        setting("visualizer", "set", "source", "default")


def use_virtual_output():
    from widget_performance_live import hypr

    outputs = json.loads(hypr("-j", "monitors"))
    virtual = "plainroot-debug-2"
    names = {output["name"] for output in outputs}
    if len(names) != 2 or virtual not in names:
        raise SystemExit("--virtual-output requires an isolated debug session with --monitors 2")
    nested = names.difference({virtual}).pop()
    # Give the debug-session launcher time to size its outer window.
    time.sleep(2)
    for rule in (
        f"{{ output = {json.dumps(nested)}, disabled = true }}",
        f'{{ output = "{virtual}", mode = "1920x1080@60", position = "0x0", scale = 1 }}',
    ):
        if hypr("eval", f"hl.monitor({rule})").strip() != "ok":
            raise SystemExit("Unable to configure the isolated virtual output")
    until(lambda: [output["name"] for output in json.loads(hypr("-j", "monitors"))] == [virtual],
          "The isolated virtual output did not become the only enabled monitor")


def measure(seconds):
    from widget_performance_live import hypr, sample, seed_weather, wait_for, widget_layers

    compositor = int((runtime / "nested-hyprland.pid").read_text())
    outputs = [{key: output[key] for key in ("name", "width", "height", "refreshRate", "scale")}
               for output in json.loads(hypr("-j", "monitors"))]
    if args.check_cpu and (len(outputs) != 1 or outputs[0]["width"] != 1920 or
                           outputs[0]["height"] != 1080 or outputs[0]["scale"] != 1 or
                           abs(outputs[0]["refreshRate"] - 60) > 1):
        raise SystemExit(f"Wave Line CPU gate requires one 1920x1080@60 output at scale 1; got {outputs}")
    measurement_env = {**env, "PLAINROOT_PROFILE_RENDER": "1" if args.check_cpu else "0",
                       "PLAINROOT_PROFILE_RENDER_STAGES": "0"}
    if args.wave_line:
        widget = {**visualizer, "settings": {"view": "wave_line", "bar_count": 1024, "gain": 4.0},
                  "bounds_percent": {"x": 0, "y": 100 * 37 / 1080, "width": 100,
                                     "height": 100 * 1043 / 1080}}
        cases = [([widget], True)]
    else:
        compact = {**visualizer, "settings": {**visualizer["settings"], "bar_count": 24}}
        wide = {**visualizer, "settings": {**visualizer["settings"], "bar_count": 512},
                "bounds_percent": {**visualizer["bounds_percent"], "width": 85.0}}
        cases = [([compact], False), ([wide], False)]
        if args.include_preset:
            seed_weather(Path(env["XDG_CACHE_HOME"]))
            measurement_env.update(https_proxy="http://127.0.0.1:9", no_proxy="")
            cases.append(([*desktop_preset["widgets"][:-1], compact], True))

    cpu_budgets = {"silent": (1.0, 3.0), "signal": (10.0, 20.0)}
    failures = []
    with audio_server() as (pipewire, wireplumber):
        for widgets, supervised in cases:
            settings = widgets[-1]["settings"]
            config.write_text(json.dumps({"version": 1, "widgets": widgets}))
            command = ([build / "plainroot-plugins/plainroot-pluginsd", "--run"]
                       if supervised else [overlay_binary, "--worker", "visualizer"])
            log = runtime / "overlay-measure.log"
            with running([*command, "--config", config], log.name, measurement_env) as process:
                wait_for(lambda: len(widget_layers()) == len(widgets), "visualizer test surfaces did not map")
                layers = widget_layers()
                overlay_pid = next(entry["pid"] for entry in layers if entry["namespace"] == "bars")
                pids = sorted({process.pid, *(entry["pid"] for entry in layers)})
                for track in ("silent", "signal"):
                    with play(track) as player:
                        until(lambda: capture_state() == ["running"], "The private capture never started")
                        time.sleep(2)
                        log_offset = log.stat().st_size
                        metrics = sample([*pids, pipewire.pid, wireplumber.pid, compositor], seconds)
                        if player.poll() is not None or capture_state() != ["running"]:
                            raise RuntimeError(f"{track} playback or capture stopped during sampling")
                        result = {"track": track, "view": settings.get("view", "bars"),
                                  "bars": settings["bar_count"], "seconds": seconds,
                                  "whole_preset": len(widgets) > 1, "overlay_pid": overlay_pid,
                                  "outputs": outputs, "processes": metrics}
                        if args.check_cpu and track == "signal":
                            rate = present_count_since(log, log_offset) / seconds
                            result["present_rate"] = round(rate, 2)
                            if rate < 55:
                                failures.append(f"signal presentation averaged {rate:.2f} presents/s (minimum 55)")
                        print(json.dumps(result), flush=True)
                        if args.check_cpu:
                            overlay = next(item for item in metrics if item["pid"] == overlay_pid)
                            mean = overlay["cpu_percent_one_core"]
                            peak = overlay["peak_cpu_percent_one_core"]
                            mean_limit, peak_limit = cpu_budgets[track]
                            if mean > mean_limit or peak > peak_limit:
                                failures.append(f"{track} CPU mean {mean:.2f}% (limit {mean_limit:g}%), "
                                                f"1 s peak {peak:.2f}% (limit {peak_limit:g}%)")
    if failures:
        raise SystemExit("Wave Line CPU gate failed\n" + "\n".join(failures))
    if args.check_cpu:
        print("Wave Line CPU gate passed", flush=True)


if args.virtual_output:
    use_virtual_output()

if args.measure_seconds:
    measure(args.measure_seconds)
else:
    desktop_test("bars")
    desktop_test("wave_line")
    desktop_override_test()
    standalone_test()
