#!/usr/bin/env python3
r"""Long-uptime trend of a running device (test catalogue LONG-3, finding F-07): reads the
status and `diag/memory` every N minutes and appends one JSON line per reading to
`tests/device/reports/trend-<host>.jsonl` (git-ignored). It never writes to the device,
so it can watch a unit in use for days without disturbing it.

    python tests\device\trend.py [http://p64.local] [--every MIN] [--hours H]
    python tests\device\trend.py [http://p64.local] --report [--since-hours H]

Sampling: one reading at once, then every MIN minutes (default 10) for H hours (default
168, a week); a reading that fails is logged as an error line and sampling goes on.
Report: the readings since the device's last restart (or the last H hours), with the
least-squares slope per day of internal free, the largest internal block, the lowest
free since boot, PSRAM and each task's stack high-water mark, and the counters that
moved (restarts, panics, panel timeouts, late frames, load and download failures).
A slope is a reading, not a verdict: the floors of `budgets.json` are printed beside
(none for `internal_min`, the allocator's lowest since boot, which no budget bounds).
Stdlib only; no Wi-Fi name, address or credential is stored.
"""

import json
import os
import sys
import time
import urllib.parse
import urllib.request
from datetime import datetime, timezone

HERE = os.path.dirname(os.path.abspath(__file__))
REPORTS = os.path.join(HERE, "reports")
BUDGETS = os.path.join(HERE, "..", "..", "budgets.json")


def arg(name, default):
    if name in sys.argv:
        return type(default)(sys.argv[sys.argv.index(name) + 1])
    return default


def get(base, path):
    with urllib.request.urlopen(base + path, timeout=15) as r:
        doc = json.loads(r.read().decode("utf-8"))
    return doc.get("data", doc)


def reading(base):
    s = get(base, "/api/v1/status")
    m = get(base, "/api/v1/diag/memory")
    h = m["heap"]
    rel = s.get("reliability", {}).get("counters", {})
    mk = s.get("makapix", {})
    return {
        "t": datetime.now(timezone.utc).isoformat(timespec="seconds"),
        "version": s["firmware"]["version"],
        "uptime_s": s["uptime_s"],
        "internal_free": h["internal"]["free"],
        "internal_largest": h["internal"]["largest_free"],
        "internal_min": h["internal"]["minimum_free"],
        "psram_free": h["psram"]["free"],
        "psram_largest": h["psram"]["largest_free"],
        "psram_min": h["psram"]["minimum_free"],
        "big_refused": s.get("heap", {}).get("big_refused"),
        "panel_frames": s["panel"]["frames"],
        "panel_timeouts": s["panel"]["timeouts"],
        "panel_stalled": s["panel"]["stalled"],
        "late": s["playback"]["late"],
        "swaps": s["playback"]["swaps"],
        "load_failures": s["playback"]["load_failures"],
        "downloads": mk.get("downloads"),
        "download_failures": mk.get("download_failures"),
        "mqtt_connected": mk.get("mqtt_connected"),
        "panic": rel.get("panic"),
        "watchdog": rel.get("watchdog"),
        "software": rel.get("software"),
        "power": rel.get("power"),
        "stacks": {t["name"]: t["stack_free"] for t in m.get("tasks", [])},
    }


def log_path(base):
    host = urllib.parse.urlparse(base).hostname or "device"
    return os.path.join(REPORTS, f"trend-{host}.jsonl")


def sample(base):
    every = arg("--every", 10.0) * 60
    end = time.time() + arg("--hours", 168.0) * 3600
    os.makedirs(REPORTS, exist_ok=True)
    path = log_path(base)
    print(f"trend: {base} every {every / 60:g} min into {path}", flush=True)
    while True:
        try:
            line = reading(base)
            msg = (f"up {line['uptime_s'] / 3600:.1f} h, internal {line['internal_free']} free, "
                   f"largest {line['internal_largest']}, min {line['internal_min']}")
        except Exception as e:  # a missed reading is a data point too
            line = {"t": datetime.now(timezone.utc).isoformat(timespec="seconds"),
                    "error": f"{type(e).__name__}: {e}"[:200]}
            msg = line["error"]
        with open(path, "a", encoding="utf-8") as f:
            f.write(json.dumps(line) + "\n")
        print(f"{line['t']} {msg}", flush=True)
        if time.time() + every > end:
            return 0
        time.sleep(every)


def slope_per_day(xs, ys):
    n = len(xs)
    if n < 3:
        return None
    mx, my = sum(xs) / n, sum(ys) / n
    sxx = sum((x - mx) ** 2 for x in xs)
    if sxx == 0:
        return None
    return sum((x - mx) * (y - my) for x, y in zip(xs, ys)) / sxx * 86400


def report(base):
    path = log_path(base)
    rows = [json.loads(l) for l in open(path, encoding="utf-8") if l.strip()]
    ok = [r for r in rows if "error" not in r]
    errors = len(rows) - len(ok)
    if not ok:
        print("no readings")
        return 1
    # Keep the run since the last restart: uptime falls at a restart.
    start = 0
    for i in range(1, len(ok)):
        if ok[i]["uptime_s"] < ok[i - 1]["uptime_s"]:
            start = i
    restarts = sum(1 for i in range(1, len(ok)) if ok[i]["uptime_s"] < ok[i - 1]["uptime_s"])
    run = ok[start:]
    since = arg("--since-hours", 0.0)
    if since:
        cut = run[-1]["uptime_s"] - since * 3600
        run = [r for r in run if r["uptime_s"] >= cut]
    first, last = run[0], run[-1]
    b = json.load(open(BUDGETS, encoding="utf-8"))
    print(f"{path}: {len(rows)} lines, {errors} failed readings, {restarts} restarts seen")
    print(f"run: {last['version']}, uptime {first['uptime_s'] / 3600:.1f} h to "
          f"{last['uptime_s'] / 3600:.1f} h, {len(run)} readings")
    xs = [r["uptime_s"] for r in run]
    span_h = (xs[-1] - xs[0]) / 3600
    if span_h < 6:
        print(f"span {span_h:.1f} h: under 6 h the slopes are noise (a page load moves the heap by kilobytes)")
    floors = {"internal_free": b.get("internal_free_min"),
              "internal_largest": b.get("internal_largest_block_min")}
    print(f"{'value':<18}{'first':>10}{'last':>10}{'lowest':>10}{'per day':>10}  floor")
    for k in ("internal_free", "internal_largest", "internal_min",
              "psram_free", "psram_largest", "psram_min"):
        ys = [r[k] for r in run]
        s = slope_per_day(xs, ys)
        print(f"{k:<18}{ys[0]:>10}{ys[-1]:>10}{min(ys):>10}"
              f"{'' if s is None else f'{s:+.0f}':>10}  {floors.get(k) or ''}")
    names = sorted(set(first["stacks"]) & set(last["stacks"]))
    moved = []
    for n in names:
        ys = [r["stacks"].get(n) for r in run if n in r["stacks"]]
        if min(ys) != ys[0]:
            moved.append(f"{n} {ys[0]}->{min(ys)}")
    print("stack high-water marks that fell: " + (", ".join(moved) or "none"))
    for k in ("panic", "watchdog", "software", "power", "panel_timeouts", "late",
              "load_failures", "download_failures", "big_refused"):
        a, z = first.get(k), last.get(k)
        if a is not None and z is not None and z != a:
            print(f"{k}: {a} -> {z}")
    stalls = sum(1 for r in run if r.get("panel_stalled"))
    mqtt_down = sum(1 for r in run if r.get("mqtt_connected") is False)
    print(f"panel stalled in {stalls} readings; MQTT down in {mqtt_down}")
    return 0


def main():
    flags_with_value = {"--every", "--hours", "--since-hours"}
    pos = [a for i, a in enumerate(sys.argv[1:], 1)
           if not a.startswith("--") and sys.argv[i - 1] not in flags_with_value]
    base = (pos[0] if pos else "http://p64.local").rstrip("/")
    return report(base) if "--report" in sys.argv else sample(base)


if __name__ == "__main__":
    sys.exit(main())
