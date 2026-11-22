"""Exercise the Weather service against an isolated HTTP and SQLite fixture."""

from collections import Counter
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path
import sqlite3
import subprocess
import sys
from tempfile import TemporaryDirectory
from threading import Lock, Thread
import time


def forecast(temperature):
    return json.dumps({"current": {"temperature_2m": temperature, "weather_code": 0}})


def main():
    with TemporaryDirectory() as directory:
        root = Path(directory)
        calls = Counter()
        lock = Lock()

        class Handler(BaseHTTPRequestHandler):
            def do_GET(self):
                with lock:
                    calls[self.path] += 1
                if self.path == "/pending":
                    (root / "pending-started").touch()
                    self.connection.settimeout(6)
                    if not self.rfile.read(1):
                        (root / "pending-cancelled").touch()
                    return
                if self.path == "/stale":
                    (root / "stale-started").touch()
                    self.send_response(503)
                    self.send_header("Content-Length", "0")
                    self.end_headers()
                    return
                body = forecast(21).encode()
                self.send_response(200)
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)

            def log_message(self, *_args):
                pass

        with ThreadingHTTPServer(("127.0.0.1", 0), Handler) as server:
            base_url = f"http://127.0.0.1:{server.server_port}"
            cache = root / "plainroot/plugins/weather"
            cache.mkdir(parents=True)
            database = cache / "forecast.sqlite3"
            now = int(time.time())
            with sqlite3.connect(database) as db:
                db.execute("CREATE TABLE forecast (url TEXT PRIMARY KEY, body TEXT NOT NULL, fetched INTEGER NOT NULL)")
                db.executemany("INSERT INTO forecast VALUES (?, ?, ?)",
                               ((f"obsolete-{index}", forecast(10), now - 3600) for index in range(70)))
                db.execute("INSERT INTO forecast VALUES (?, ?, ?)", (base_url + "/stale", forecast(17), now - 1000))
            listener = Thread(target=server.serve_forever)
            listener.start()
            try:
                env = {**os.environ, "XDG_CACHE_HOME": directory, "NO_PROXY": "*", "no_proxy": "*"}
                subprocess.run([sys.argv[1], base_url, root], check=True, timeout=15, env=env)
            finally:
                server.shutdown()
                listener.join()
            assert calls == {"/shared": 1, "/stale": 1, "/pending": 1}, calls
            with sqlite3.connect(database) as db:
                assert db.execute("SELECT count(*) FROM forecast").fetchone()[0] == 64


if __name__ == "__main__":
    main()
