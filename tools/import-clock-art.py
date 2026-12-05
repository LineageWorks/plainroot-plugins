"""Import Clock v1.1 artwork and prepare masks for desktop theme colors."""
from copy import deepcopy
from pathlib import Path
import argparse
import json
import shutil
import xml.etree.ElementTree as ET

NS = "{http://www.w3.org/2000/svg}"
ET.register_namespace("", NS[1:-1])

# Dial layers are packed left to right in the same order face.canvas.lua draws them.
DIAL_PAINTS = [{
    "#edf4fc",
}, {
    "#547ca6", "#788898",
}, {
    "#10243d",
}, {
    "#168cf0",
}]


def svg(width, height):
    return ET.Element(NS + "svg", {"viewBox": f"0 0 {width} {height}"})


def mask(element, paints):
    copy = deepcopy(element)
    for node in copy.iter():
        for attr in ("fill", "stroke"):
            value = node.get(attr)
            if value and value.startswith("#"):
                node.set(attr, "#fff" if value in paints else "none")
        # Open SVG paths with implicit black fill represent stroked marks.
        if node.tag == NS + "path" and "stroke" in node.attrib:
            node.attrib.setdefault("fill", "none")
    return copy


def import_clock(repo, out):
    src = repo / "plugins/clock"
    manifest = json.loads((src / "manifest.json").read_text())
    analog = out / "analog"
    digital = out / "digital"
    analog.mkdir(parents=True, exist_ok=True)
    digital.mkdir(parents=True, exist_ok=True)
    shutil.copytree(src / "backgrounds", out / "backgrounds", dirs_exist_ok=True)
    shutil.copyfile(repo / "LICENSE", out / "LICENSE")
    # The light and dark masters share geometry. Use one mask set for any palette.
    analog_src = src / "faces/analog/light"
    for dial in manifest["analog"]:
        master = ET.parse(analog_src / (dial + ".svg")).getroot()
        atlas = svg(640, 160)
        for i, paints in enumerate(DIAL_PAINTS):
            layer = ET.SubElement(atlas, NS + "g", {"transform": f"translate({i * 160} 0)"})
            layer.extend(mask(master, paints))
        ET.ElementTree(atlas).write(analog / (dial + ".svg"), encoding="utf-8")
    for part in ("hour", "minute", "second", "railway-second", "cap"):
        master = ET.parse(analog_src / (part + ".svg")).getroot()
        ET.ElementTree(mask(master, {"#10243d", "#ff9138", "#e84d45"})).write(
            analog / (part + ".svg"), encoding="utf-8")

    for style in manifest["digital"]:
        folder = src / "faces/digital" / style
        if not folder.is_dir():
            continue
        if (folder / "light").is_dir():
            folder /= "light"
        strip = svg(264, 50)
        for index, glyph in enumerate([*map(str, range(10)), "colon"]):
            master = ET.parse(folder / (glyph + ".svg")).getroot()
            assert master.attrib["viewBox"] == "0 0 24 50"
            # Keep the original dim guide segments for the seven-segment style.
            for segment in master:
                if segment.get("stroke") == "#203b55":
                    segment.set("stroke-opacity", ".18")
            group = ET.SubElement(strip, NS + "g", {"transform": f"translate({index * 24} 0)"})
            group.extend(mask(master, {"#10243d", "#8ddcff", "#203b55"}))
        ET.ElementTree(strip).write(digital / (style + ".svg"), encoding="utf-8")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("plainroot_art", type=Path)
    args = parser.parse_args()
    import_clock(args.plainroot_art, Path(__file__).resolve().parents[1] / "packages/clock/art")
