"""Measure widget CPU, memory, wakeups, and surfaces in a private Hyprland session."""

import argparse
from contextlib import nullcontext
import json
import os
from pathlib import Path
import sqlite3
import subprocess
import sys
import time

source = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(source.parent / "plainroot-panel/tests"))
from panel_performance_live import cpu_ticks, memory, running, thread_snapshot
from output_lifecycle import hypr, wait_for


def seed_weather(cache):
    directory = cache / "plainroot/plugins/weather"
    directory.mkdir(parents=True, exist_ok=True)
    url = ("https://api.open-meteo.com/v1/forecast?latitude=32.70087&longitude=35.29719"
           "&timezone=auto&forecast_days=2&current=temperature_2m,weather_code"
           "&daily=temperature_2m_min,temperature_2m_max,precipitation_probability_max")
    body = json.dumps({"current": {"temperature_2m": 17, "weather_code": 0},
                       "daily": {"temperature_2m_min": [11, 10], "temperature_2m_max": [18, 21],
                                 "precipitation_probability_max": [10, 40]}})
    with sqlite3.connect(directory / "forecast.sqlite3") as database:
        database.execute("CREATE TABLE IF NOT EXISTS forecast "
                         "(url TEXT PRIMARY KEY, body TEXT NOT NULL, fetched INTEGER NOT NULL)")
        database.execute("INSERT OR REPLACE INTO forecast VALUES (?, ?, ?)",
                         (url, body, int(time.time())))


def widget_layers():
    result = []
    for output in json.loads(hypr("-j", "layers")).values():
        result.extend(item for item in output["levels"]["1"]
                      if item["namespace"].startswith("org.plainroot.Plugins.") or
                      item["namespace"] == "bars")
    return result


def process_info(pid):
    root = Path(f"/proc/{pid}")
    command = (root / "cmdline").read_bytes().split(b"\0")
    role = root.joinpath("comm").read_text().strip()
    if b"--worker" in command:
        role = command[command.index(b"--worker") + 1].decode()
    elif b"--clock-worker" in command:
        role = "clock package"
    return {"pid": pid, "role": role, "ticks": cpu_ticks(root / "stat"),
            "memory_kib": memory(root), "threads": thread_snapshot(root),
            "open_fds": len(list((root / "fd").iterdir()))}


def report(before, after, seconds, peak):
    frequency = os.sysconf("SC_CLK_TCK")
    threads = []
    for tid, final in after["threads"].items():
        initial = before["threads"].get(tid, {"ticks": 0, "switches": 0})
        threads.append({"tid": int(tid), "name": final["name"],
                        "cpu_percent_one_core": round(100 * (final["ticks"] - initial["ticks"]) /
                                                      (seconds * frequency), 3),
                        "context_switches": final["switches"] - initial["switches"]})
    return {"pid": after["pid"], "role": after["role"],
            "cpu_percent_one_core": round(100 * (after["ticks"] - before["ticks"]) /
                                          (seconds * frequency), 3),
            "peak_cpu_percent_one_core": round(peak, 3),
            "memory_start_kib": before["memory_kib"], "memory_end_kib": after["memory_kib"],
            "open_fds": after["open_fds"],
            "threads": sorted(threads, key=lambda thread: thread["cpu_percent_one_core"], reverse=True)}


def sample(pids, seconds):
    paths = {pid: Path(f"/proc/{pid}/stat") for pid in pids}
    before = {pid: process_info(pid) for pid in pids}
    last = {pid: values["ticks"] for pid, values in before.items()}
    peak = dict.fromkeys(pids, 0.0)
    frequency = os.sysconf("SC_CLK_TCK")
    began = previous = time.monotonic()
    for second in range(1, seconds + 1):
        time.sleep(max(0, began + second - time.monotonic()))
        now = time.monotonic()
        for pid, path in paths.items():
            try:
                ticks = cpu_ticks(path)
            except FileNotFoundError as error:
                raise RuntimeError(f"{before[pid]['role']} PID {pid} exited during sampling") from error
            peak[pid] = max(peak[pid], 100 * (ticks - last[pid]) / ((now - previous) * frequency))
            last[pid] = ticks
        previous = now
    duration = previous - began
    return [report(before[pid], process_info(pid), duration, peak[pid]) for pid in pids]


def repeats(original, outputs):
    return [dict(original, id=f"{original['id']}-{index + 1}",
                 output=outputs[index % len(outputs)],
                 bounds_percent={**original["bounds_percent"], "x": 2 + 24 * index})
            for index in range(3)]


def count_frames(path, began, ended):
    presents = 0
    for line in path.read_text().splitlines():
        if " event=stage " not in line or " stage=present_call " not in line:
            continue
        timestamp = int(line.split(" steady_ns=", 1)[1].split(" ", 1)[0]) / 1e9
        presents += began <= timestamp <= ended
    return presents


def nvidia_framebuffer_memory(pids):
    # Driver accounting is read after CPU sampling. pmon reports whole MB.
    result = subprocess.check_output(["nvidia-smi", "pmon", "-c", "1", "-s", "m"],
                                     text=True, timeout=5)
    measurements = []
    for line in result.splitlines():
        fields = line.split()
        if len(fields) >= 5 and all(fields[index].isdigit() for index in (0, 1, 3)):
            gpu, pid, framebuffer = (int(fields[index]) for index in (0, 1, 3))
            if pid in pids:
                measurements.append({"gpu": gpu, "pid": pid, "framebuffer_mb": framebuffer})
    return measurements


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("build", type=Path)
    parser.add_argument("--seconds", type=int, default=65)
    parser.add_argument("--frames", action="store_true",
                        help="Count presents in a separate run with render tracing enabled")
    parser.add_argument("--nvidia-memory", action="store_true",
                        help="Read NVIDIA process framebuffer memory after each CPU sample")
    parser.add_argument("--cases", nargs="+", default=["empty", "clock", "preset", "clock-three", "weather-three"],
                        choices=["empty", "clock", "weather", "visualizer", "preset", "clock-three", "weather-three"])
    args = parser.parse_args()
    runtime_path = os.environ.get("XDG_RUNTIME_DIR")
    if not runtime_path or runtime_path != os.environ.get("PLAINROOT_DEBUG_SESSION_RUNTIME_DIR"):
        raise SystemExit("Run the benchmark inside an isolated PlainrootDE debug session.")
    if args.seconds < 1:
        raise SystemExit("Sampling duration must be positive.")
    runtime = Path(runtime_path)
    build = args.build.resolve()
    seed_weather(Path(os.environ["XDG_CACHE_HOME"]))
    compositor = int((runtime / "nested-hyprland.pid").read_text())
    env = {**os.environ, "PIPEWIRE_REMOTE": "plainroot-benchmark-no-audio",
           "PLAINROOT_PROFILE_RENDER": "0", "PLAINROOT_PROFILE_RENDER_STAGES": str(int(args.frames)),
           "no_proxy": "", "NO_PROXY": "",
           "https_proxy": "http://127.0.0.1:9"}
    outputs = json.loads(hypr("-j", "monitors"))
    names = [output["name"] for output in outputs]
    clock, weather, visualizer = json.loads((source / "config/desktop.json").read_text())["widgets"]
    cases = {"empty": [], "clock": [clock], "weather": [weather], "visualizer": [visualizer],
             "preset": [clock, weather, visualizer], "clock-three": repeats(clock, names),
             "weather-three": repeats(weather, names)}
    for case in args.cases:
        widgets = cases[case]
        config = runtime / "widget-benchmark.json"
        config.write_text(json.dumps({"version": 1, "widgets": widgets}))
        start = time.monotonic()
        trace_path = runtime / "widget-frames.log"
        trace_output = trace_path.open("w") if args.frames else nullcontext()
        with trace_output as trace, running(
            [build / "plainroot-plugins/plainroot-pluginsd", "--run", "--config", config],
            env=env, stderr=trace,
        ) as host:
            if widgets:
                wait_for(lambda: len(widget_layers()) == len(widgets), f"{case} layers did not appear")
            mapped = time.monotonic() - start
            time.sleep(4)
            layers = widget_layers()
            workers = sorted({item["pid"] for item in layers})
            began = time.monotonic()
            metrics = sample([host.pid, *workers, compositor], args.seconds)
            ended = time.monotonic()
            summary = {"case": case, "seconds": args.seconds, "audio": "unavailable",
                       "outputs": [{key: output[key] for key in
                                    ("name", "width", "height", "refreshRate", "scale", "transform")}
                                   for output in outputs],
                       "seconds_to_all_surfaces_mapped": round(mapped, 3),
                       "surfaces": len(layers), "processes": metrics,
                       "widget_cpu_percent_one_core": round(sum(p["cpu_percent_one_core"] for p in metrics[:-1]), 3),
                       "widget_pss_mib": round(sum(p["memory_end_kib"]["Pss"] for p in metrics[:-1]) / 1024, 2)}
            if args.frames:
                summary["present_calls"] = count_frames(trace_path, began, ended)
            if args.nvidia_memory:
                summary["nvidia_framebuffer"] = nvidia_framebuffer_memory([host.pid, *workers, compositor])
            print(json.dumps(summary), flush=True)
        wait_for(lambda: not widget_layers(), f"{case} layers were not retired")


if __name__ == "__main__":
    main()
