#!/usr/bin/env python3
r"""The Makapix client against a fake Makapix Club on this PC (decision D49; finding F-38,
decision D50). The test build only: its hook `makapix_host` sends the device's API
requests and downloads to `fake_makapix.py` over plain HTTP.

1. Listing and play: the Promoted playset is listed from the fake (the RPC when paired,
   the anonymous feed otherwise), its files downloaded, and one of them played.
2. Truncated files: new posts whose files never arrive whole. None may play; the device
   must not restart; how often each is asked for again is recorded (F-38 says: for ever).
3. HTTP 429 with `Retry-After`: every request refused for some minutes. The show must go
   on and the device must not restart; how many requests it sends meanwhile, by kind,
   is recorded. This is the measurement D50 asks for before any change of behaviour, so
   the rates are reported, not judged.
4. Back to normal: the minutes until the device lists from the fake again.

The settings, the playset and the hook are put back at the end, whatever happened. A
size-limit change is what makes the device list again at once (an existing behaviour:
every channel is walked again when the limits change), so the test moves the lower
limit and puts it back.

    python tests\device\makapix_fake_smoke.py [http://p64.local] [--port 8064] [--minutes-429 3]
        [--recovery-minutes 16]

Since D51 (2026-12-18) phases 2 and 3 are checks, not only measurements: a file is asked
for at most three times in a row, and under 429 the device waits out each Retry-After.

Writes `reports/makapix_fake-<time>.json`. Exit 1 on a failure, 2 (SKIP) without the
test build, the network or the time.
"""

import json
import os
import socket
import sys
import time
import urllib.parse
from datetime import datetime

import harness
import api_smoke
from api_smoke import check, request, skipped, playset_restored
from fake_makapix import Fake


def arg(name, default):
    if name in sys.argv:
        return type(default)(sys.argv[sys.argv.index(name) + 1])
    return default


def local_ip_towards(host):
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.connect((socket.gethostbyname(host), 80))
    ip = s.getsockname()[0]
    s.close()
    return ip


def hook(base, host):
    st, j = request(base, "POST", "/api/v1/test", {"makapix_host": host})
    return st == 200 and j["data"].get("makapix_host") == host


def refreshes(base):
    return harness.status(base)["makapix"]["refreshes"]


def relist(base, toggle):
    """Moves the lower size limit, which walks every channel again at once. The limit
    snaps to 16, 32, 64 or 128 (`settings.hpp` `snap_min_side`), so the test moves it
    between 16 and 32: a value that snaps to the current one changes nothing."""
    st, _ = request(base, "PUT", "/api/v1/settings", {"makapix": {"min_size": toggle}})
    return st == 200


def wait(seconds, cond, step=2.0):
    deadline = time.time() + seconds
    while time.time() < deadline:
        v = cond()
        if v:
            return v
        time.sleep(step)
    return None


def main():
    pos = [a for i, a in enumerate(sys.argv[1:], 1)
           if not a.startswith("--") and sys.argv[i - 1] not in ("--port", "--minutes-429", "--recovery-minutes")]
    base = (pos[0] if pos else "http://p64.local").rstrip("/")
    port = arg("--port", 8064)
    minutes_429 = arg("--minutes-429", 3.0)
    recovery_minutes = arg("--recovery-minutes", 16.0)

    s0 = harness.status(base)
    if not s0.get("test_hooks"):
        return skipped("needs the test build (CONFIG_P64_TEST_HOOKS)")
    if not s0["network"]["connected"] or not s0["time"]["synced"]:
        return skipped("needs the network and the time")
    paired = s0["makapix"]["state"] == "paired"
    up0, panics0 = s0["uptime_s"], s0["reliability"]["counters"]["panic"]

    fake = Fake(local_ip_towards(urllib.parse.urlparse(base).hostname), port, posts=12).start()
    listing = "query" if paired else "promoted"
    result = {"paired": paired, "version": s0["firmware"]["version"], "fake": fake.host}
    print("fake Makapix at %s; the device is %s" % (fake.host, "paired" if paired else "not paired"))

    def alive():
        s = harness.status(base)
        return s, s["uptime_s"] >= up0 and s["reliability"]["counters"]["panic"] == panics0

    os.makedirs(os.path.join(os.path.dirname(__file__), "reports"), exist_ok=True)
    stamp = datetime.now().strftime("%Y%m%d-%H%M%S")
    with open(os.path.join(os.path.dirname(__file__), "reports", "makapix_fake-%s-settings-before.json" % stamp),
              "w", encoding="utf-8") as f:
        json.dump(harness.settings(base), f, indent=1)
    try:
        with harness.settings_restored(base) as original, playset_restored(base):
          try:
              mk = original["makapix"]
              low_a = 32 if mk["min_size"] != 32 else 16
              low_b = 16 if low_a == 32 else 32
              st, _ = request(base, "PUT", "/api/v1/settings", {
                  "show": {"main_state": "animation_show", "auto_swap_seconds": 10},
                  "makapix": {"max_size": max(mk["max_size"], 64)}})
              check(st == 200, "settings for the run")
              check(hook(base, fake.host), "the hook points the device at the fake")
              request(base, "POST", "/api/v1/action/play_playset", {"name": "Promoted"})
              relist(base, low_a)

              # 1. Listing, downloads, play.
              t = fake.now()
              listed = wait(120, lambda: fake.count(listing, t, 200))
              check(bool(listed), "the device lists Promoted from the fake (%s)" % listing)
              got = wait(120, lambda: fake.count("file", t, 200) >= 3)
              check(bool(got), "the device downloads from the fake's file host (%d files)" % fake.count("file", t, 200))

              def playing_fake():
                  s = harness.status(base)
                  a = s["playback"]["artwork"]
                  return a.get("post_id") if a.get("provider") == "makapix" and fake.is_fake(a.get("post_id")) else None

              pid = wait(120, playing_fake)
              check(bool(pid), "an artwork from the fake plays (post %s)" % pid)

              # 2. Truncated files.
              bad = fake.add_posts(4, truncated=True)
              failures0 = harness.status(base)["makapix"]["download_failures"]
              t = fake.now()
              r0 = refreshes(base)
              relist(base, low_b)
              check(bool(wait(60, lambda: refreshes(base) > r0)), "the device lists again (the new posts)")
              time.sleep(120)
              played_bad, s_ok = set(), True
              for _ in range(3):
                  s, ok = alive()
                  s_ok = s_ok and ok
                  if s["playback"]["artwork"].get("post_id") in bad:
                      played_bad.add(s["playback"]["artwork"]["post_id"])
                  time.sleep(3)
              asks = {b: fake.file_requests(b) for b in bad}
              check(s_ok, "no restart while files arrive cut short")
              check(not played_bad, "no truncated file plays")
              check(all(n >= 1 for n in asks.values()), "every truncated file was asked for (%s)" % asks)
              # F-38 (D51): the third failure in a row passes a file over until the next listing.
              check(all(n <= 3 for n in asks.values()), "no truncated file is asked for more than 3 times")
              s = harness.status(base)
              check(s["playback"]["prepared"], "the show still has an artwork ready")
              # F-40: until 2026-12-18 the first failed download deadlocked the worker on its
              # own lock, and the show and the web server behind it; the status above answering
              # is the proof, the counter says the failures happened.
              check(s["makapix"]["download_failures"] > failures0,
                    "the failed downloads are counted (%d) and the device still answers" %
                    (s["makapix"]["download_failures"] - failures0))
              result["truncated_requests_in_2_min"] = asks
              print("     F-38: the truncated files were asked for %s times in %d s" % (sorted(asks.values()), fake.now() - t))

              # 3. HTTP 429 everywhere.
              fake.mode, fake.retry_after = "429", 120
              t = fake.now()
              relist(base, low_a)
              check(bool(wait(60, lambda: fake.count(listing, t, 429))), "the device's listing meets the 429")
              frames0 = s["panel"]["frames"]
              time.sleep(minutes_429 * 60)
              s, ok = alive()
              check(ok, "no restart under 429")
              check(s["panel"]["frames"] > frames0 and s["panel"]["timeouts"] == 0, "the panel runs on under 429")
              check(s["playback"]["prepared"] and not s["playback"]["no_artwork"], "the show plays on under 429")
              kinds = sorted({k for _, _, k, _ in fake.log if not k.startswith("file:")})
              rates = {k: round(fake.rate(k, t), 2) for k in kinds if fake.count(k, t)}
              result["rate_per_minute_under_429"] = rates
              result["minutes_429"] = minutes_429
              # F-38 (D51): every request waits out the Retry-After. In 3 minutes with 120 s
              # that is the refusal that starts the pause and the one after each pause ends.
              refused = fake.count(None, t, 429)
              allowed = 1 + int(minutes_429 * 60 // fake.retry_after) + 1
              result["requests_under_429"] = refused
              check(refused <= allowed, "the device waits out Retry-After (%d requests in %g min, at most %d)" %
                    (refused, minutes_429, allowed))
              print("     D50: requests per minute under 429 (Retry-After 120 s): %s" % rates)

              # 4. Back to normal: when does it list again by itself?
              fake.mode = "ok"
              t = fake.now()
              back = wait(recovery_minutes * 60, lambda: fake.count(listing, t, 200), step=5)
              result["relisted_after_s"] = round(fake.now() - t) if back else None
              print("     after the 429s ended the device listed again after %s s" % result["relisted_after_s"])
              check(True, "recovery recorded")
          finally:
            # First of all the device stops talking to the fake, before the settings and
            # the playset are put back (a wedged device must not keep the hook: 2026-12-18).
            try:
                hook(base, "")
            except Exception as e:  # noqa: BLE001
                print("FAIL the hook could not be cleared: %s" % e)
                api_smoke.failures += 1
        # The card keeps the last listing: until the real site has listed again, the
        # Promoted index holds the fake's posts, which the real file host does not have
        # (2026-12-18: the next test restarted the device 6 s after the hook was cleared,
        # and the cardless test met an index of fake posts at every boot). The settings
        # put back above change the size limit, which lists every channel again; this
        # waits for that listing, and makes one if the limit did not change.
        r0 = refreshes(base)
        if not wait(20, lambda: refreshes(base) > r0):
            lo = harness.settings(base)["makapix"]["min_size"]
            relist(base, 32 if lo != 32 else 16)
            relist(base, lo)
        check(bool(wait(120, lambda: refreshes(base) > r0, step=3)),
              "the device lists from the real site again before the test ends")
        time.sleep(5)  # the index is written to the card when the walk ends
    finally:
        fake.stop()
        os.makedirs(os.path.join(os.path.dirname(__file__), "reports"), exist_ok=True)
        path = os.path.join(os.path.dirname(__file__), "reports",
                            "makapix_fake-%s.json" % stamp)
        with open(path, "w", encoding="utf-8") as f:
            json.dump(dict(result, log=fake.log), f, indent=1)
        print("report: " + path)
    s = harness.status(base)
    check(s["uptime_s"] >= up0 and s["reliability"]["counters"]["panic"] == panics0, "no restart in the whole run")
    print("%d failures" % api_smoke.failures)
    return 1 if api_smoke.failures else 0


if __name__ == "__main__":
    sys.exit(main())
