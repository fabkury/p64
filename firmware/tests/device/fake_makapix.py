#!/usr/bin/env python3
r"""A fake Makapix Club for the device tests (decision D49), HTTP side: the API and the
file host on one plain-HTTP port of this PC. The test build's hook points the device at
it: `POST /api/v1/test {"makapix_host": "<this PC>:<port>"}` (and `""` to go back).

What it serves (the shapes of reference/makapix/docs/player, as the firmware reads them
in `p64_makapix/src/api.cpp` and `contract.cpp`):

- `GET  /api/feed/promoted`        the anonymous listing (`items`, `next_cursor`, `has_more`)
- `POST /api/player/rpc`           `query_posts` (`posts`, ...), `submit_reaction`,
                                   `revoke_reaction`, `get_playset`
- `POST /api/player/events/view`   a view, answered 202 with `{}`
- `GET  /api/player/p/<sqid>`      one post
- `GET  /<shard>/<uuid>.gif`       the file host

The artworks are small GIFs made here with Pillow, one colour each, post ids from 900001,
storage keys in a namespace no real post has (`fa4e....`), so an artwork from the fake is
recognisable on the device and in its cache; the keys also carry the run's own number,
so a file cached by an earlier run is not found again. The pairing, the credentials and the MQTT
broker are not served: a paired device keeps its real pairing and broker (D49: they come
later, with the NVS snapshot).

Faults, set on the instance while it runs: `mode` = "ok" | "429" | "500" | "truncate"
(files only: a Content-Length longer than what is sent, then the connection closes);
`retry_after` (seconds, sent with 429); `delay_s` before every answer. Every request is
recorded in `log` as (seconds since start, method, kind, status), never its headers: a
paired device sends its real token, which is neither printed nor kept.

    python tests\device\fake_makapix.py [--port 8064] [--posts 12]   (serves until Ctrl+C)
"""

import io
import json
import sys
import threading
import time
import urllib.parse
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

from PIL import Image

FIRST_ID = 900001
SHARD = "fa/4e"


RUN = int(time.time()) & 0xFFFF  # a run's own storage keys: a cached file of an earlier run is not reused


def uuid_for(i):
    return "fa4e%04x-%04x-4000-8000-%012x" % (i & 0xFFFF, RUN, i)


def gif_bytes(i, side=64):
    hue = (i * 47) % 256
    frames = []
    for f in range(2):
        img = Image.new("RGB", (side, side), ((hue + f * 40) % 256, (255 - hue) % 256, (i * 91 + f * 80) % 256))
        for y in range(side // 4, side * 3 // 4):  # a square, so the frames differ visibly
            for x in range(side // 4 + f * 4, side * 3 // 4 + f * 4):
                img.putpixel((x % side, y), (255, 255, 255))
        frames.append(img.convert("P", palette=Image.ADAPTIVE))
    out = io.BytesIO()
    frames[0].save(out, "GIF", save_all=True, append_images=frames[1:], duration=500, loop=0)
    return out.getvalue()


def padded_gif(i, size):
    """A valid GIF of `size` bytes: the picture of gif_bytes(i) with comment extension
    blocks before its trailer, which every decoder skips. For the memory worst case
    (NC-D3): the file costs its full size in every buffer it passes through."""
    base = gif_bytes(i)
    assert base[-1:] == b"\x3b"
    need = size - len(base) - 3  # the extension's 2-byte header and its terminator
    blocks = bytearray()
    while need > 0:
        n = min(255, need - 1) if need > 1 else 1
        blocks += bytes([n]) + b"p" * n
        need -= n + 1
    data = base[:-1] + b"\x21\xfe" + bytes(blocks) + b"\x00" + b"\x3b"
    return data


class Fake:
    def __init__(self, host_ip, port=8064, posts=12):
        self.host = "%s:%d" % (host_ip, port)
        self.port = port
        self.mode = "ok"
        self.retry_after = 120
        self.delay_s = 0.0
        self.t0 = time.time()
        self.log = []
        self.lock = threading.Lock()
        self.posts = []
        self.files = {}
        self.truncated = set()  # file paths always served cut short, whatever the mode
        self.add_posts(posts)
        self.server = ThreadingHTTPServer(("0.0.0.0", port), self._handler())
        self.server.daemon_threads = True
        self.thread = threading.Thread(target=self.server.serve_forever, daemon=True)

    def add_posts(self, n, truncated=False, size=0):
        """Adds n posts at the head of the listing (newest first), their files cut short
        when `truncated`, padded to `size` bytes when given; returns their ids."""
        added = []
        for _ in range(n):
            pid = FIRST_ID + len(self.posts)
            uuid = uuid_for(pid)
            path = "/%s/%s.gif" % (SHARD, uuid)
            self.files[path] = padded_gif(pid, size) if size else gif_bytes(pid)
            if truncated:
                self.truncated.add(path)
            post = {
                "id": pid, "post_id": pid, "kind": "artwork", "public_sqid": "fake%d" % pid,
                "title": "fake %d" % pid, "storage_key": uuid,
                "art_url": "http://%s%s" % (self.host, path),
                "width": 64, "height": 64, "frame_count": 2,
                "created_at": "2026-12-01T00:00:00Z", "artwork_modified_at": "2026-12-01T00:00:00Z",
                "files": [{"format": "gif", "is_native": True, "file_bytes": len(self.files[path])}],
            }
            with self.lock:
                self.posts.insert(0, post)
            added.append(pid)
        return added

    def file_requests(self, post_id):
        path = "/%s/%s.gif" % (SHARD, uuid_for(post_id))
        with self.lock:
            return sum(1 for _, _, k, _ in self.log if k == "file:" + path)

    def start(self):
        self.thread.start()
        return self

    def stop(self):
        self.server.shutdown()
        self.server.server_close()

    def record(self, method, kind, status):
        with self.lock:
            self.log.append((round(time.time() - self.t0, 2), method, kind, status))

    def count(self, kind=None, since=0.0, status=None):
        with self.lock:
            return sum(1 for t, _, k, s in self.log
                       if t >= since and ((kind is None and not k.startswith("file:")) or k == kind)
                       and (status is None or s == status))

    def now(self):
        return time.time() - self.t0

    def is_fake(self, post_id):
        return FIRST_ID <= int(post_id or 0) < FIRST_ID + len(self.posts)

    def rate(self, kind, since):
        """Requests of a kind per minute since `since` (seconds since start)."""
        span = max(self.now() - since, 1.0)
        return self.count(kind, since) * 60.0 / span

    def _handler(self):
        fake = self

        class Handler(BaseHTTPRequestHandler):
            protocol_version = "HTTP/1.1"

            def log_message(self, *a):
                pass

            def body(self):
                n = int(self.headers.get("Content-Length") or 0)
                raw = self.rfile.read(n) if n else b""
                try:
                    return json.loads(raw or b"{}")
                except ValueError:
                    return {}

            def send(self, status, payload, kind, ctype="application/json", length=None):
                data = payload if isinstance(payload, bytes) else json.dumps(payload).encode()
                self.send_response(status)
                self.send_header("Content-Type", ctype)
                self.send_header("Content-Length", str(length if length is not None else len(data)))
                if status == 429:
                    self.send_header("Retry-After", str(fake.retry_after))
                self.end_headers()
                try:
                    self.wfile.write(data)
                    if length is not None and length > len(data):
                        self.close_connection = True  # truncated: the promised rest never comes
                except OSError:
                    pass
                fake.record(self.command, kind, status)

            def fault(self, kind):
                if fake.delay_s:
                    time.sleep(fake.delay_s)
                if fake.mode == "429":
                    self.send(429, {"detail": "Too many requests"}, kind)
                    return True
                if fake.mode == "500":
                    self.send(500, {"detail": "fake failure"}, kind)
                    return True
                return False

            def page(self, cursor, key):
                start = int(cursor) if cursor and cursor.isdigit() else 0
                items = fake.posts[start:start + 50]
                nxt = start + 50
                more = nxt < len(fake.posts)
                return {key: items, "next_cursor": str(nxt) if more else None, "has_more": more}

            def do_GET(self):
                url = urllib.parse.urlparse(self.path)
                if url.path == "/api/feed/promoted":
                    if self.fault("promoted"):
                        return
                    q = urllib.parse.parse_qs(url.query)
                    self.send(200, self.page((q.get("cursor") or [""])[0], "items"), "promoted")
                elif url.path.startswith("/api/player/p/"):
                    if self.fault("post"):
                        return
                    sqid = url.path.rsplit("/", 1)[-1]
                    post = next((p for p in fake.posts if p["public_sqid"] == sqid), None)
                    self.send(200 if post else 404, post or {"detail": "not found"}, "post")
                elif url.path in fake.files:
                    fake.record("GET", "file:" + url.path, 0)  # per-file count, beside the kind
                    if self.fault("file"):
                        return
                    data = fake.files[url.path]
                    if fake.mode == "truncate" or url.path in fake.truncated:
                        self.send(200, data[: len(data) // 2], "file", "image/gif", length=len(data))
                    else:
                        self.send(200, data, "file", "image/gif")
                else:
                    self.send(404, {"detail": "not found"}, "other")

            def do_POST(self):
                url = urllib.parse.urlparse(self.path)
                req = self.body()
                if url.path == "/api/player/rpc":
                    what = req.get("request_type", "")
                    kind = {"query_posts": "query", "submit_reaction": "reaction", "revoke_reaction": "reaction",
                            "get_playset": "playset"}.get(what, "rpc")
                    if self.fault(kind):
                        return
                    if kind == "query":
                        self.send(200, dict(self.page(req.get("cursor") or "", "posts"), success=True), kind)
                    elif kind == "playset":
                        self.send(200, {"success": True, "channels": []}, kind)
                    else:
                        self.send(200, {"success": True}, kind)
                elif url.path == "/api/player/events/view":
                    if self.fault("view"):
                        return
                    self.send(202, {}, "view")
                else:
                    self.send(404, {"detail": "not found"}, "other")

        return Handler


def main():
    port = int(sys.argv[sys.argv.index("--port") + 1]) if "--port" in sys.argv else 8064
    posts = int(sys.argv[sys.argv.index("--posts") + 1]) if "--posts" in sys.argv else 12
    import socket
    ip = socket.gethostbyname(socket.gethostname())
    fake = Fake(ip, port, posts).start()
    print("fake Makapix at http://%s (%d posts); Ctrl+C stops" % (fake.host, posts), flush=True)
    try:
        while True:
            time.sleep(10)
            print("%d requests so far" % len(fake.log), flush=True)
    except KeyboardInterrupt:
        fake.stop()


if __name__ == "__main__":
    sys.exit(main())
