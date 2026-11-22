"""Verify visualizer presentation with generated WAVs and a private PipeWire server."""

from array import array
from contextlib import contextmanager
import json
import math
import os
from pathlib import Path
import shutil
import subprocess
import sys
import time
import wave

if len(sys.argv) != 2:
    raise SystemExit("Usage: visualizer_activity_live.py WORKSPACE_BUILD")
build = Path(sys.argv[1]).resolve()
runtime_path = os.environ.get("XDG_RUNTIME_DIR")
if not runtime_path or runtime_path != os.environ.get("PLAINROOT_DEBUG_SESSION_RUNTIME_DIR"):
    raise SystemExit("Run the visualizer test inside an isolated PlainrootDE debug session.")
runtime = Path(runtime_path)
source = Path(__file__).resolve().parents[1]
env = {**os.environ, "PIPEWIRE_REMOTE": "pipewire-0", "PIPEWIRE_RUNTIME_DIR": str(runtime)}
env.pop("PIPEWIRE_CONFIG_NAME", None)
conf = runtime / "pipewire" / "pipewire.conf.d"
conf.mkdir(parents=True, exist_ok=True)
shutil.copyfile("/usr/share/pipewire/pipewire.conf", conf.parent / "pipewire.conf")
(conf / "70-widget-fixture.conf").write_text("""
context.objects = [{
  factory = adapter
  args = {
    factory.name = support.null-audio-sink
    node.name = plainroot-benchmark-sink
    media.class = Audio/Sink
    audio.position = [ FL FR ]
  }
}]
""")
server = {**env, "PIPEWIRE_CONFIG_DIR": str(conf.parent)}
for name, amplitude in [("silent", 0), ("signal", 15000)]:
    with wave.open(str(runtime / f"{name}.wav"), "wb") as audio:
        audio.setparams((1, 2, 48000, 0, "NONE", ""))
        data = array("h", (int(amplitude * math.sin(2 * math.pi * 440 * i / 48000))
                           for i in range(4800))).tobytes()
        audio.writeframes(data * 150)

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
    return any(node.get("info", {}).get("props", {}).get("node.name") ==
               "plainroot-benchmark-sink" for node in dump())

@contextmanager
def audio_server():
    with running(["pipewire"], "fixture-pipewire.log", server):
        until(sound_ready, "Private PipeWire sink did not appear")
        with running(["wireplumber", "--profile", "policy"], "fixture-wireplumber.log"):
            until(lambda: len(dump()) > 30, "WirePlumber did not connect")
            yield

preset = json.loads((source / "config/desktop.json").read_text())
preset["widgets"] = preset["widgets"][-1:]
config = runtime / "visualizer.json"
config.write_text(json.dumps(preset))
profile_path = runtime / "overlay.log"

def frames():
    return profile_path.read_text().count("stage=present_call ")

def capture_state():
    return [node["info"]["state"] for node in dump()
            if node.get("info", {}).get("props", {}).get("node.name") == "plainroot-audio-capture"]

def play(name):
    return running(["pw-play", "--target", "plainroot-benchmark-sink", str(runtime / f"{name}.wav")],
                   "fixture-play.log")

with running([build / "plainroot-plugins/plainroot-audio-visualizer-overlay", "--debug",
              "--config", config, "--worker", "visualizer"], profile_path.name,
             {**env, "PLAINROOT_PROFILE_RENDER_STAGES": "1"}) as overlay:
    until(lambda: frames() > 0, "The disconnected overlay never presented")
    initial = frames()
    time.sleep(1)
    print("disconnected frames", frames() - initial, flush=True)
    assert frames() == initial
    with audio_server():
        with play("silent"):
            until(lambda: capture_state() == ["running"], "The private capture never started")
            initial = frames()
            time.sleep(2)
            print("silent frames", frames() - initial, flush=True)
            assert frames() == initial
        initial = frames()
        with play("signal"):
            until(lambda: frames() > initial + 10, "The overlay did not respond to audio")
            print("active frames", frames() - initial, flush=True)
        time.sleep(1)
        initial = frames()
        time.sleep(1)
        print("settled frames", frames() - initial, flush=True)
        assert frames() == initial
    time.sleep(1)
    initial = frames()
    with audio_server():
        with play("signal"):
            until(lambda: frames() > initial + 10, "The overlay did not recover after the PipeWire server restarted")
            print("server recovery frames", frames() - initial, flush=True)
