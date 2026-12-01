"""Review the frontend locally with production GET data and blocked mutations.

Run: python3 tools/review_dashboard.py
Open: http://127.0.0.1:8632
"""
from http.server import SimpleHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from urllib.error import HTTPError, URLError
from urllib.request import urlopen
import argparse

FRONTEND = Path(__file__).resolve().parents[1] / "frontend"
UPSTREAM = "https://kohli-home-aqi.vercel.app"
ALLOWED = {"/api/data", "/api/config", "/api/overnight-summary"}


class ReviewHandler(SimpleHTTPRequestHandler):
    def __init__(self, *args, **kwargs):
        super().__init__(*args, directory=str(FRONTEND), **kwargs)

    def do_GET(self):
        if not self.path.startswith("/api/"):
            return super().do_GET()
        if self.path.split("?", 1)[0] not in ALLOWED:
            return self.send_error(404)
        try:
            with urlopen(UPSTREAM + self.path, timeout=30) as response:
                body = response.read()
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Cache-Control", "no-store")
            self.end_headers()
            self.wfile.write(body)
        except (HTTPError, URLError, TimeoutError) as error:
            self.send_error(502, "Production readings unavailable: " + str(error))

    def do_PUT(self):
        self.send_error(403, "Device settings cannot be changed from the review preview")

    do_POST = do_PUT
    do_DELETE = do_PUT
    do_PATCH = do_PUT


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", type=int, default=8632)
    args = parser.parse_args()
    print(f"Dashboard review: http://127.0.0.1:{args.port} (device writes blocked)", flush=True)
    ThreadingHTTPServer(("127.0.0.1", args.port), ReviewHandler).serve_forever()
