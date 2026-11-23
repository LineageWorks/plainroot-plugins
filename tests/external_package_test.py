"""Check a user-selected package in an isolated XDG data hierarchy."""

import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile


PACKAGE_ID = "com.example.MinuteWidget"
MANIFEST = f'''return {{
  api_version = 1,
  id = "{PACKAGE_ID}",
  runtime = "clock",
  services = {{ timer = {{ script = "timer.service.lua" }} }},
  widgets = {{ minute = {{ script = "minute.widget.lua", service = "timer" }} }},
}}
'''
SERVICE = '''return function(input)
  return { minute = string.format("%02d", input.minute) }
end
'''
VIEW = '''return {
  api_version = 1,
  root = { type = "label", text = "", binding = "minute" },
}
'''


def install(directory, manifest=MANIFEST):
    directory.mkdir(parents=True, exist_ok=True)
    (directory / "plugin.lua").write_text(manifest, encoding="utf-8")
    (directory / "timer.service.lua").write_text(SERVICE, encoding="utf-8")
    (directory / "minute.widget.lua").write_text(VIEW, encoding="utf-8")


def main(executable):
    executable = Path(executable).resolve(strict=True)
    with tempfile.TemporaryDirectory(prefix="plainroot-external-package-") as directory:
        root = Path(directory)
        system_data = root / "system"
        user_data = root / "user"
        config = root / "layout.json"
        env = {
            **os.environ,
            "LC_ALL": "C",
            "XDG_DATA_HOME": str(user_data),
            "XDG_DATA_DIRS": f"ignored-relative:{system_data}",
        }
        config.write_text(json.dumps({"version": 1, "widgets": [{
            "id": "minute-fixture",
            "plugin": PACKAGE_ID,
            "widget": "minute",
            "output": "default",
            "bounds": {"x": 20, "y": 30, "width": 220, "height": 120},
            "settings": {"time_format": "24h"},
        }]}), encoding="utf-8")

        def check():
            return subprocess.run(
                [executable, "--config", str(config), "--check"],
                cwd=root, env=env, text=True, capture_output=True, timeout=15,
            )

        def expect_error(expected):
            result = check()
            assert result.returncode != 0 and expected in result.stderr, result

        expect_error("plugin package is not installed")
        system_package = system_data / "plainroot-plugins/packages" / PACKAGE_ID
        install(system_package)
        result = check()
        assert result.returncode == 0 and result.stdout.startswith("minute-fixture "), result

        user_package = user_data / "plainroot/plugins/packages" / PACKAGE_ID
        install(user_package, MANIFEST.replace("api_version = 1", "api_version = 2"))
        expect_error("invalid plugin manifest")
        install(user_package, MANIFEST.replace('service = "timer"', 'service = "absent"'))
        expect_error("unknown plugin service")

        install(user_package)
        assert check().returncode == 0
        (user_package / "timer.service.lua").unlink()
        (user_package / "timer.service.lua").symlink_to(system_package / "timer.service.lua")
        expect_error("plugin resource escapes its package")


if __name__ == "__main__":
    main(sys.argv[1])
