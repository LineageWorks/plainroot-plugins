"""Import clock artwork from a plainroot-art checkout, packing digits into strips."""
from pathlib import Path
import argparse
import json
import shutil
import xml.etree.ElementTree as ET


def import_clock(repo, out):
    src = repo / "plugins/clock"
    manifest = json.loads((src / "manifest.json").read_text())
    shutil.copytree(src / "faces/analog", out / "analog", dirs_exist_ok=True)
    shutil.copytree(src / "backgrounds", out / "backgrounds", dirs_exist_ok=True)
    shutil.copyfile(repo / "LICENSE", out / "LICENSE")
    ns = "{http://www.w3.org/2000/svg}"
    ET.register_namespace("", ns[1:-1])
    for style in manifest["digital"]:
        folder = src / "faces/digital" / style
        if not folder.is_dir():
            continue
        for theme in ["light", "dark"] if (folder / "light").is_dir() else [""]:
            strip = ET.Element(ns + "svg", {"viewBox": "0 0 264 50"})
            for index, glyph in enumerate([*map(str, range(10)), "colon"]):
                digit = ET.parse(folder / theme / (glyph + ".svg")).getroot()
                assert digit.attrib["viewBox"] == "0 0 24 50"
                group = ET.SubElement(strip, ns + "g", {"transform": f"translate({index * 24} 0)"})
                group.extend(digit)
            target = out / "digital" / theme
            target.mkdir(parents=True, exist_ok=True)
            ET.ElementTree(strip).write(target / (style + ".svg"), encoding="utf-8")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("plainroot_art", type=Path)
    args = parser.parse_args()
    import_clock(args.plainroot_art, Path(__file__).resolve().parents[1] / "packages/clock/art")
