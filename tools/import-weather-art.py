"""Build the widget's redistributable scenes from a plainroot-art checkout."""
import argparse
import io
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import xml.etree.ElementTree as ET

import cairo


def import_scenes(source, destination):
    manifest = json.loads((source / "scene-manifest.json").read_text())
    layers = json.loads((source / "animation-manifest.json").read_text())["layerOrder"]
    if layers != ["sky", "clouds", "landscape", "foreground", "effects"]:
        raise ValueError("unexpected weather animation layer order")
    with tempfile.TemporaryDirectory() as temp:
        work = Path(temp) / "weather"
        shutil.copytree(source, work)
        subprocess.run([sys.executable, work / "generate-dynamic.py"], check=True)
        for profile, (width, height) in manifest["sizes"].items():
            scale = 768 / max(width, height)
            w, h = round(width * scale), round(height * scale)
            for condition in manifest["conditions"]:
                scene = work / "scenes" / profile / condition
                out = destination / profile / condition
                out.mkdir(parents=True, exist_ok=True)
                subprocess.run(["ffmpeg", "-loglevel", "error", "-y", "-i", scene / "scene.webp",
                                "-vf", f"scale={w}:{h}:flags=lanczos", "-c:v", "libwebp",
                                "-quality", "90", out / "scene.webp"], check=True)
                # The preview identifies scenes with actual motion, including sunrise and sunset.
                animated = ET.parse(scene / "animated.svg")
                if not any(tag.tag.rsplit("}", 1)[-1].startswith("animate") for tag in animated.iter()):
                    continue
                # Keep the five transparent layers in one texture, in manifest order.
                atlas = cairo.ImageSurface(cairo.FORMAT_ARGB32, 3 * w, 2 * h)
                context = cairo.Context(atlas)
                for i, name in enumerate(layers):
                    png = subprocess.check_output(["rsvg-convert", "-w", str(w), "-h", str(h),
                                                   scene / (name + ".svg")])
                    layer = cairo.ImageSurface.create_from_png(io.BytesIO(png))
                    context.set_source_surface(layer, (i % 3) * w, (i // 3) * h)
                    context.paint()
                atlas.write_to_png(str(out / "layers.png"))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("plainroot_art", type=Path)
    args = parser.parse_args()
    package = Path(__file__).resolve().parents[1] / "packages" / "weather"
    source = args.plainroot_art / "plugins" / "weather"
    for icon in (package / "icons").glob("weather-*.svg"):
        shutil.copyfile(source / "icons/scalable/status" / icon.name, icon)
    import_scenes(source, package / "scenes")
